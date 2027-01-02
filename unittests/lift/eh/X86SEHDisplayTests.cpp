//===- X86SEHDisplayTests.cpp - x86 SEH as real code in the decompile view ===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// An x86 `_except_handler3` frame compiles a `__finally` to one body inside
/// its function, entered by the runtime at the scope's handler and on the
/// normal path by a `call`, and its filters to code that runs in the function's
/// frame. These tests give the pipeline that machine code byte for byte and pin
/// what the decompile view prints: the clauses as C, with the frame's upkeep
/// gone.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/low/X86/RegistrationDisplayFrame.h"
#include "../../../lib/pipeline/PipelineLLVMDetail.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

constexpr va_t kBase = 0x400000;
constexpr va_t kText = 0x401000;
constexpr va_t kRData = 0x402000;
constexpr va_t kPersonality = 0x401f00;
constexpr va_t kOther = 0x401e00;

void emit32(std::vector<uint8_t> &Out, uint32_t Value) {
  for (unsigned Byte = 0; Byte < 4; ++Byte)
    Out.push_back(static_cast<uint8_t>(Value >> (Byte * 8)));
}

class Frame {
public:
  std::vector<uint8_t> Text;
  std::vector<uint8_t> RData;

  va_t here() const { return kText + Text.size(); }

  void bytes(std::initializer_list<uint8_t> Bytes) {
    Text.insert(Text.end(), Bytes);
  }

  /// `push ebp; mov ebp, esp; push -1; push table; push handler;
  /// mov eax, fs:[0]; push eax; mov fs:[0], esp; sub esp, 0x10;
  /// mov [ebp - 0x18], esp`
  void prologue() {
    bytes({0x55, 0x8b, 0xec, 0x6a, 0xff, 0x68});
    emit32(Text, kRData);
    Text.push_back(0x68);
    emit32(Text, kPersonality);
    bytes({0x64, 0xa1, 0, 0, 0, 0, 0x50, 0x64, 0x89, 0x25, 0, 0, 0, 0});
    bytes({0x83, 0xec, 0x10, 0x89, 0x65, 0xe8});
  }

  /// clang-cl's frame, with its record in words below what it pushes after EBP:
  /// `push ebp; mov ebp, esp; push ebx; push edi; push esi; sub esp, 0x10;
  /// mov [ebp - 0x24], esp; mov dword [ebp - 0x10], -1;
  /// mov dword [ebp - 0x14], table; lea eax, [ebp - 0x1c];
  /// mov dword [ebp - 0x18], handler; mov ecx, fs:[0]; mov [ebp - 0x1c], ecx;
  /// mov fs:[0], eax`
  void slotPrologue() {
    bytes({0x55, 0x89, 0xe5, 0x53, 0x57, 0x56, 0x83, 0xec, 0x10});
    bytes({0x89, 0x65, 0xdc});
    bytes({0xc7, 0x45, 0xf0, 0xff, 0xff, 0xff, 0xff});
    bytes({0xc7, 0x45, 0xec});
    emit32(Text, kRData);
    bytes({0x8d, 0x45, 0xe4});
    bytes({0xc7, 0x45, 0xe8});
    emit32(Text, kPersonality);
    bytes({0x64, 0x8b, 0x0d, 0, 0, 0, 0});
    bytes({0x89, 0x4d, 0xe4});
    bytes({0x64, 0xa3, 0, 0, 0, 0});
  }

  /// `mov ecx, [ebp - 0x1c]; mov fs:[0], ecx; add esp, 0x10; pop esi; pop edi;
  /// pop ebx; pop ebp; ret`
  void slotEpilogue() {
    bytes({0x8b, 0x4d, 0xe4, 0x64, 0x89, 0x0d, 0, 0, 0, 0});
    bytes({0x83, 0xc4, 0x10, 0x5e, 0x5f, 0x5b, 0x5d, 0xc3});
  }

  /// `mov dword ptr [ebp - 0x10], Level`
  void slotLevel(int32_t Level) {
    bytes({0xc7, 0x45, 0xf0});
    emit32(Text, static_cast<uint32_t>(Level));
  }

  /// `mov ecx, [ebp - 0x10]; mov fs:[0], ecx; mov esp, ebp; pop ebp; ret`
  void epilogue() {
    bytes({0x8b, 0x4d, 0xf0, 0x64, 0x89, 0x0d, 0, 0, 0, 0, 0x8b, 0xe5, 0x5d,
           0xc3});
  }

  /// `mov dword ptr [ebp - 4], Level`
  void level(int32_t Level) {
    bytes({0xc7, 0x45, 0xfc});
    emit32(Text, static_cast<uint32_t>(Level));
  }

  void alignedLevel(int32_t Value) {
    bytes({0xc7, 0x46, 48});
    emit32(Text, static_cast<uint32_t>(Value));
  }

  va_t alignedPrologue(bool InstallWithAX = false) {
    // EBP still addresses the arguments. ESI names the aligned allocation,
    // with the parent EBP at +24, saved ESP at +28 and record at +36.
    bytes({0x55, 0x89, 0xe5, 0x53, 0x57, 0x56, 0x83, 0xe4, 0xf8, 0x83, 0xec,
           0x38});
    const va_t Definition = here();
    bytes({0x89, 0xe6, 0x89, 0x6e, 24, 0x89, 0x66, 28});
    alignedLevel(-1);
    bytes({0xc7, 0x46, 44});
    emit32(Text, kRData);
    bytes({0x8d, uint8_t(InstallWithAX ? 0x46 : 0x56), 36, 0xc7, 0x46, 40});
    emit32(Text, kPersonality);
    bytes({0x64, 0x8b, 0x3d, 0, 0, 0, 0, 0x89, 0x7e, 36, 0x64, 0x89,
           uint8_t(InstallWithAX ? 0x05 : 0x15), 0, 0, 0, 0});
    return Definition;
  }

  va_t alignedEpilogue(uint8_t Parent,
                       std::initializer_list<uint8_t> InHandler = {},
                       std::initializer_list<uint8_t> Shared = {},
                       uint8_t Result = 8) {
    bytes({0x8b, 0x46, Result});
    alignedLevel(-1);
    const auto Past = jumpForward();
    const auto Handler = here();
    bytes({0x8b, 0x65, 0xe8, 0x8d, 0x75, 0xcc, 0x8b, 0x6e, Parent});
    bytes(InHandler);
    bytes({0x8b, 0x46, Result});
    alignedLevel(-1);
    landJump(Past);
    bytes(Shared);
    bytes({0x8b, 0x4e, 36, 0x64, 0x89, 0x0d, 0, 0, 0, 0, 0x8d, 0x65, 0xf4, 0x5e,
           0x5f, 0x5b, 0x5d, 0xc3});
    return Handler;
  }

  /// `mov eax, [ebp + 8]; add dword ptr [eax], Amount`
  void addToArgument(uint8_t Amount) {
    bytes({0x8b, 0x45, 0x08, 0x83, 0x00, Amount});
  }

  /// `call Target`, patched by address.
  void call(va_t Target) {
    Text.push_back(0xe8);
    emit32(Text, static_cast<uint32_t>(Target - (here() + 4)));
  }

  /// `jmp rel8`, whose target comes later: returns where to patch it.
  size_t jumpForward() {
    bytes({0xeb, 0});
    return Text.size() - 1;
  }

  void landJump(size_t At) {
    Text[At] = static_cast<uint8_t>(Text.size() - (At + 1));
  }

  size_t callForward() {
    Text.push_back(0xe8);
    emit32(Text, 0);
    return Text.size() - 4;
  }

  void landCall(size_t At) {
    const uint32_t Offset = static_cast<uint32_t>(Text.size() - (At + 4));
    for (unsigned Byte = 0; Byte < 4; ++Byte)
      Text[At + Byte] = static_cast<uint8_t>(Offset >> (Byte * 8));
  }

  void scope(int32_t Enclosing, va_t Filter, va_t Handler) {
    emit32(RData, static_cast<uint32_t>(Enclosing));
    emit32(RData, static_cast<uint32_t>(Filter));
    emit32(RData, static_cast<uint32_t>(Handler));
  }

  BinaryImage build() {
    for (unsigned Word = 0; Word < 3; ++Word)
      emit32(RData, 0);
    // A plain function the frame calls, `int other(int) { return arg; }`, and
    // the runtime handler past them.
    Text.resize(kOther - kText, 0xcc);
    bytes({0x8b, 0x44, 0x24, 0x04, 0xc3});
    Text.resize(kPersonality - kText, 0xcc);
    Text.push_back(0xc3);

    BinaryImage Img;
    Img.Arch = Arch::X86;
    Img.Bits = Bitness::Bits32;
    Img.Format = BinaryFormat::COFF;
    Img.Base = kBase;
    Img.Entry = kText;
    Segment TextSeg;
    TextSeg.Name = ".text";
    TextSeg.VA = kText;
    TextSeg.Size = TextSeg.FileSz = Text.size();
    TextSeg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    TextSeg.Data = Text;
    Section TextSection;
    TextSection.Name = TextSeg.Name;
    TextSection.VA = TextSeg.VA;
    TextSection.Size = TextSection.FileSz = TextSeg.Size;
    TextSection.Flags = TextSeg.Flags;
    Img.Sections.push_back(std::move(TextSection));
    Img.Segments.push_back(std::move(TextSeg));
    Segment RDataSeg;
    RDataSeg.Name = ".rdata";
    RDataSeg.VA = kRData;
    RDataSeg.Size = RDataSeg.FileSz = std::max<size_t>(RData.size(), 16);
    RDataSeg.Flags = SegmentFlags::Readable;
    RDataSeg.Data = RData;
    RDataSeg.Data.resize(RDataSeg.Size, 0);
    Section RDataSection;
    RDataSection.Name = RDataSeg.Name;
    RDataSection.VA = RDataSeg.VA;
    RDataSection.Size = RDataSection.FileSz = RDataSeg.Size;
    RDataSection.Flags = RDataSeg.Flags;
    Img.Sections.push_back(std::move(RDataSection));
    Img.Segments.push_back(std::move(RDataSeg));
    for (const auto &[Name, Addr] :
         {std::pair<const char *, va_t>{"guarded", kText},
          {"other", kOther},
          {"_except_handler3", kPersonality}}) {
      Symbol Sym;
      Sym.Name = Name;
      Sym.Addr = Addr;
      Sym.IsFunc = true;
      Img.Symbols.push_back(std::move(Sym));
    }
    coff_loader::parseX86RegistrationExceptions(Img);
    return Img;
  }
};

/// The text of the function named `guarded`.
std::string decompileGuarded(const BinaryImage &Img) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions COpts;
  COpts.TheArch = Arch::X86;
  COpts.Format = BinaryFormat::COFF;
  EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, COpts));
  OS.flush();
  const size_t At = Source.find(" guarded(");
  if (At == std::string::npos)
    return Source;
  int Depth = 0;
  for (size_t I = Source.find('{', At); I < Source.size(); ++I) {
    if (Source[I] == '{')
      ++Depth;
    else if (Source[I] == '}' && --Depth == 0)
      return Source.substr(At, I - At + 1);
  }
  return Source.substr(At);
}

bool has(const std::string &Text, const std::string &Part) {
  return Text.find(Part) != std::string::npos;
}

size_t count(const std::string &Text, const std::string &Part) {
  size_t N = 0;
  for (size_t At = Text.find(Part); At != std::string::npos;
       At = Text.find(Part, At + 1))
    ++N;
  return N;
}

/// What the first `__finally` of \p Text holds.
std::string finallyClause(const std::string &Text) {
  const size_t At = Text.find("__finally {");
  if (At == std::string::npos)
    return {};
  int Depth = 0;
  for (size_t I = Text.find('{', At); I < Text.size(); ++I) {
    if (Text[I] == '{')
      ++Depth;
    else if (Text[I] == '}' && --Depth == 0)
      return Text.substr(At, I - At + 1);
  }
  return Text.substr(At);
}

// __try { *arg0 += 1; } __finally { *arg0 += 2; }
BinaryImage makeFinally(bool ClearsFlag = false) {
  Frame F;
  F.prologue();
  F.level(0);
  if (ClearsFlag)
    F.bytes({0xc7, 0x45, 0xe4, 1, 0, 0, 0}); // mov dword [ebp - 0x1c], 1
  F.addToArgument(1);
  F.level(-1);
  if (ClearsFlag)
    F.bytes({0xc7, 0x45, 0xe4, 0, 0, 0, 0}); // mov dword [ebp - 0x1c], 0
  const size_t ToBody = F.callForward();
  const size_t ToEnd = F.jumpForward();
  const va_t Body = F.here();
  F.landCall(ToBody);
  if (ClearsFlag)
    F.bytes({0x83, 0x7d, 0xe4, 0x00, 0x75, 0x06}); // cmp [ebp - 0x1c], 0; jne
  F.addToArgument(2);
  F.bytes({0xc3});
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, 0, Body);
  return F.build();
}

/// A minimal runtime-compatible frame for checking LowIR display ownership
/// independently of the decoder's choice of block boundaries.
LowFunc displayFrameForRanges() {
  LowFunc Func;
  Func.Entry = kText;
  auto &EH = Func.ExceptionMetadata.emplace();
  EH.CodeRange = {kText, kText + 16};
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.Personality = ExceptionPersonality::ExceptHandler3;
  EH.Registration.emplace().SeededTryLevel = -1;
  Func.RegistrationStates.emplace();
  LowBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = kText;
  Entry.EndAddr = kText + 16;
  const NdVar FP = NdVar::reg(x86reg::RBP, 4);
  LowOp Frame;
  Frame.Opcode = NdOp::COPY;
  Frame.Addr = kText;
  Frame.Output = FP;
  Frame.addInput(NdVar::reg(x86reg::RSP, 4));
  Entry.Ops.push_back(Frame);
  LowOp Record;
  Record.Opcode = NdOp::INT_SUB;
  Record.Addr = kText + 4;
  Record.Output = NdVar::tmp(0, 4);
  Record.addInput(FP);
  Record.addInput(NdVar::scalar(16, 4));
  Entry.Ops.push_back(Record);
  LowOp Install;
  Install.Opcode = NdOp::STORE;
  Install.Addr = kText + 8;
  Install.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  Install.addInput(NdVar::scalar(0, 4));
  Install.addInput(Record.Output);
  Entry.Ops.push_back(Install);
  Func.Blocks.push_back(std::move(Entry));
  return Func;
}

TEST(X86SEHDisplay, CheckFrameAccessWorkBeforeChangingTheBody) {
  for (uint16_t Width : std::array<uint16_t, 3>{0, 4, UINT16_MAX}) {
    SCOPED_TRACE(Width);
    LowFunc F = displayFrameForRanges();
    const auto End = F.ExceptionMetadata->CodeRange.End;
    auto &Block = F.Blocks.front();
    Block.EndAddr = End + 4;
    LowOp Load;
    Load.Addr = End;
    Load.Opcode = NdOp::LOAD;
    Load.Output = NdVar::tmp(8, Width);
    Load.addInput(NdVar::reg(x86reg::RBP, 4));
    if (Width == UINT16_MAX)
      Block.Ops.insert(Block.Ops.end(),
                       limits::kMaxRegistrationEHStateWork / Width + 1, Load);
    else
      Block.Ops.push_back(Load);
    x86_registration::prepareRegistrationDisplayFrame(F, nullptr);
    EXPECT_EQ(F.ExceptionMetadata->CodeRange.End, Width == 4 ? End + 4 : End);
  }
}

TEST(X86SEHDisplay, ADeferredFrameDoesNotBindTheWholeUnitToTheOriginalImage) {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  std::vector<MedFunc> Unit(2);
  auto &Guarded = Unit.front();
  Guarded.AnalysisOnly = Guarded.CompleteLiftCoverage = true;
  Guarded.ExceptionMetadata.emplace()
      .Registration.emplace()
      .Scopes.emplace_back();
  Guarded.RegistrationStates.emplace().Display.emplace();
  const auto NeedsImage = [&] {
    return pipeline_detail::needsOriginalImageStorage(Image, Unit);
  };
  EXPECT_FALSE(NeedsImage());
  Guarded.ExceptionMetadata->Cxx.emplace();
  EXPECT_TRUE(NeedsImage());
  Guarded.ExceptionMetadata->Cxx.reset();
  Guarded.CompleteLiftCoverage = false;
  EXPECT_TRUE(NeedsImage());
  Guarded.CompleteLiftCoverage = true;
  Guarded.UnsafeIndirectBranchAddresses.insert(kText);
  EXPECT_TRUE(NeedsImage());
  Guarded.UnsafeIndirectBranchAddresses.clear();
  Guarded.HasUnresolvedSEHFrame = true;
  EXPECT_TRUE(NeedsImage());
  Guarded.HasUnresolvedSEHFrame = false;
  EXPECT_FALSE(NeedsImage());

  // An unrelated analysis body or an unbounded physical dispatch still
  // needs the same original storage in every shard.
  auto &Other = Unit.back();
  Other.AnalysisOnly = Other.CompleteLiftCoverage = true;
  EXPECT_TRUE(NeedsImage());
  auto &Table = Other.JumpTables.emplace_back();
  Table.AnalysisOnly = Table.HasBaseAddr = Table.HasDispatchSlotMap = true;
  Table.Targets = {kText, kText + 8};
  EXPECT_TRUE(NeedsImage());
  Other.AnalysisOnly = false;
  EXPECT_FALSE(NeedsImage());
  Guarded.RegistrationStates->Display.reset();
  EXPECT_TRUE(NeedsImage());
}

TEST(X86SEHDisplay, FinallyCallMembershipPreservesRangeUnions) {
  constexpr va_t Root = kText + 0x100;
  // Nested, overlapping, adjacent and separated blocks in non-address ID
  // order. Empty and reversed extents contain no call target.
  const std::array<ExceptionAddressRange, 7> Ranges = {
      {{Root, Root + 40},
       {Root + 8, Root + 16},
       {Root + 64, Root + 80},
       {Root + 36, Root + 48},
       {Root + 48, Root + 56},
       {Root + 60, Root + 60},
       {Root + 90, Root + 85}}};
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    LowFunc Func = displayFrameForRanges();
    Func.ExceptionMetadata->Registration->Scopes.push_back({-1, 0, Root, true});
    for (size_t I = 0; I < Ranges.size(); ++I) {
      LowBlock Body;
      Body.Id = static_cast<int>(I) + 1;
      Body.StartAddr = Ranges[I].Begin;
      Body.EndAddr = Ranges[I].End;
      if (!I)
        for (size_t J = 1; J < Ranges.size(); ++J)
          Body.Succs.push_back(static_cast<int>(J) + 1);
      else
        Body.Preds = {1};
      if (I == 2) {
        LowOp Return;
        Return.Opcode = NdOp::RETURN;
        Return.Addr = Body.StartAddr;
        Body.Ops.push_back(Return);
      }
      Func.Blocks.push_back(std::move(Body));
    }
    std::set<va_t> ExpectedCalls;
    for (unsigned Offset = 0; Offset < 100; ++Offset) {
      const va_t Target = Root - 1 + Offset;
      LowBlock Site;
      Site.Id = static_cast<int>(Ranges.size()) + 1 + Offset;
      Site.StartAddr = kText + 0x200 + Offset * 8;
      Site.EndAddr = Site.StartAddr + 8;
      Site.Preds = {0};
      Func.Blocks[0].Succs.push_back(Site.Id);
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = Site.StartAddr;
      Call.addInput(NdVar::scalar(Target, 4));
      Site.Ops.push_back(Call);
      if (std::any_of(Ranges.begin(), Ranges.end(), [&](const auto &Range) {
            return Target >= Range.Begin && Target < Range.End;
          }))
        ExpectedCalls.insert(Call.Addr);
      Func.Blocks.push_back(std::move(Site));
    }
    if (Reverse)
      std::reverse(Func.Blocks.begin(), Func.Blocks.end());
    x86_registration::prepareRegistrationDisplayFrame(Func, nullptr);
    ASSERT_TRUE(Func.RegistrationStates->Display);
    EXPECT_EQ(Func.RegistrationStates->Display->NoValueCalls, ExpectedCalls);
  }
}

TEST(X86SEHDisplay, SingleBlockFinallyKeepsHalfOpenMembership) {
  constexpr va_t Root = kText + 0x100;
  for (va_t End : {Root + 16, Root, Root - 8}) {
    SCOPED_TRACE(End);
    LowFunc Func = displayFrameForRanges();
    Func.ExceptionMetadata->Registration->Scopes.push_back({-1, 0, Root, true});
    LowBlock Body;
    Body.Id = 1;
    Body.StartAddr = Root;
    Body.EndAddr = End;
    LowOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = Root;
    Body.Ops.push_back(Return);
    Func.Blocks.push_back(std::move(Body));
    std::set<va_t> ExpectedCalls;
    for (unsigned Offset = 0; Offset < 19; ++Offset) {
      const va_t Target = Root - 1 + Offset;
      LowBlock Site;
      Site.Id = 2 + Offset;
      Site.StartAddr = kText + 0x200 + Offset * 8;
      Site.EndAddr = Site.StartAddr + 8;
      Site.Preds = {0};
      Func.Blocks[0].Succs.push_back(Site.Id);
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = Site.StartAddr;
      Call.addInput(NdVar::scalar(Target, 4));
      Site.Ops.push_back(Call);
      if (Target >= Root && Target < End)
        ExpectedCalls.insert(Call.Addr);
      Func.Blocks.push_back(std::move(Site));
    }
    x86_registration::prepareRegistrationDisplayFrame(Func, nullptr);
    ASSERT_TRUE(Func.RegistrationStates->Display);
    EXPECT_EQ(Func.RegistrationStates->Display->NoValueCalls, ExpectedCalls);
  }
}

TEST(X86SEHDisplay, AFinallyInvalidatesOnlyItsUnprovedReturnRegisters) {
  constexpr va_t Root = kText + 0x100;
  constexpr va_t CallVA = kText + 0x200;
  const auto Family = gprFamilyOf(Arch::X86, x86reg::RSI);
  ASSERT_TRUE(Family);
  for (unsigned Width : {1, 2, 4}) {
    for (bool Known : {false, true}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Known);
      LowFunc F = displayFrameForRanges();
      F.AnalysisOnly = true;
      F.ExceptionMetadata->Registration->Scopes.push_back({-1, 0, Root, true});
      auto &Handler = F.Blocks.emplace_back();
      Handler.Id = 1;
      Handler.StartAddr = Root;
      Handler.EndAddr = Root + 8;
      auto &Change = Handler.Ops.emplace_back();
      Change.Opcode = Known ? NdOp::COPY : NdOp::INT_ADD;
      Change.Addr = Root;
      Change.Output = NdVar::reg(x86reg::RSI, 4);
      if (!Known)
        Change.addInput(Change.Output);
      Change.addInput(NdVar::scalar(7, 4));
      auto &Back = Handler.Ops.emplace_back();
      Back.Opcode = NdOp::RETURN;
      Back.Addr = Root + 4;
      auto &Site = F.Blocks.emplace_back();
      Site.Id = 2;
      Site.StartAddr = CallVA;
      Site.EndAddr = CallVA + 12;
      Site.Preds = {0};
      F.Blocks[0].Succs = {Site.Id};
      auto &Call = Site.Ops.emplace_back();
      Call.Opcode = NdOp::CALL;
      Call.Addr = CallVA;
      Call.addInput(NdVar::scalar(Root, 4));
      auto &Read = Site.Ops.emplace_back();
      Read.Opcode = NdOp::STORE;
      Read.Addr = CallVA + 5;
      Read.addInput(NdVar::dataAddress(kText + 0x1000, 4));
      Read.addInput(NdVar::reg(x86reg::RSI, Width));
      auto &Return = Site.Ops.emplace_back();
      Return.Opcode = NdOp::RETURN;
      Return.Addr = CallVA + 11;
      x86_registration::prepareRegistrationDisplayFrame(F, nullptr);
      ASSERT_TRUE(F.RegistrationStates->Display);
      auto &Facts = *F.RegistrationStates->Display;
      ASSERT_TRUE(Facts.NoValueCalls.count(CallVA));
      if (Known) {
        EXPECT_TRUE(Facts.FinallyClobbers.empty());
        EXPECT_TRUE(llvm::any_of(Site.Ops, [](const LowOp &Op) {
          return Op.Addr == CallVA && Op.Opcode == NdOp::COPY &&
                 Op.Output == NdVar::reg(x86reg::RSI, 4) &&
                 Op.Inputs[0] == NdVar::scalar(7, 4);
        }));
        continue;
      }
      ASSERT_EQ(Facts.FinallyClobbers.size(), 1U);
      auto &Changed = Facts.FinallyClobbers.at({CallVA, 0});
      EXPECT_EQ(Changed.Target, Root);
      EXPECT_EQ(Changed.Families, 1U << *Family);
      LowToMedConverter Convert;
      Convert.setSEHSourceProjectionEnabled(true);
      auto Med = Convert.convert(F, Arch::X86, BinaryFormat::COFF);
      const auto &TRI = getTargetRegInfo(Arch::X86);
      const MedOp *Found = nullptr;
      for (const auto &Block : Med.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.Addr == CallVA)
            Found = &Op;
      ASSERT_NE(Found, nullptr);
      EXPECT_TRUE(callClobbersRegister(*Found, x86reg::RSI, Width, TRI,
                                       BinaryFormat::COFF));
      EXPECT_FALSE(callClobbersRegister(*Found, x86reg::RDI, Width, TRI,
                                        BinaryFormat::COFF));
      EXPECT_TRUE(llvm::any_of(Med.CallClobbers, [&](const auto &C) {
        return C.CallSiteId == Found->CallSiteId &&
               C.Value.RegOff == x86reg::RSI && !C.PreservedPrefixSize;
      }));
      Changed.Target += 4;
      EXPECT_THROW((void)Convert.convert(F, Arch::X86, BinaryFormat::COFF),
                   LowToMedConversionError);
    }
  }
}

TEST(X86SEHDisplay, OverlappingFinallyBodiesKeepRootOrder) {
  for (bool FirstReturns : {false, true}) {
    SCOPED_TRACE(FirstReturns);
    LowFunc Func = displayFrameForRanges();
    constexpr va_t Root = kText + 0x100;
    auto &Scopes = Func.ExceptionMetadata->Registration->Scopes;
    Scopes = {{-1, 0, Root + 16, true}, {-1, 0, Root, true}};
    for (int I = 0; I < 2; ++I) {
      LowBlock Body;
      Body.Id = I + 1;
      Body.StartAddr = Root + I * 16;
      Body.EndAddr = Root + 64;
      if ((I == 0) == FirstReturns) {
        LowOp Return;
        Return.Opcode = NdOp::RETURN;
        Return.Addr = Body.StartAddr;
        Body.Ops.push_back(Return);
      }
      Func.Blocks.push_back(std::move(Body));
    }
    LowBlock Site;
    Site.Id = 3;
    Site.StartAddr = kText + 0x200;
    Site.EndAddr = Site.StartAddr + 16;
    Site.Preds = {0};
    Func.Blocks[0].Succs = {3};
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = Site.StartAddr;
    Call.addInput(NdVar::scalar(Root + 24, 4));
    Site.Ops.push_back(Call);
    LowOp After;
    After.Opcode = NdOp::COPY;
    After.Addr = Site.StartAddr + 8;
    After.Output = NdVar::reg(x86reg::RAX, 4);
    After.addInput(NdVar::scalar(7, 4));
    Site.Ops.push_back(After);
    Func.Blocks.push_back(std::move(Site));
    x86_registration::prepareRegistrationDisplayFrame(Func, nullptr);
    ASSERT_TRUE(Func.RegistrationStates->Display);
    EXPECT_TRUE(
        Func.RegistrationStates->Display->NoValueCalls.count(Call.Addr));
    EXPECT_EQ(Func.Blocks.back().Ops.back().Opcode,
              FirstReturns ? NdOp::COPY : NdOp::NOP);
  }
}

TEST(X86SEHDisplay, FinallyHoldsItsBodyAndTheCallGoes) {
  const std::string Text = decompileGuarded(makeFinally());
  EXPECT_TRUE(has(Text, "__try {")) << Text;
  EXPECT_TRUE(has(Text, "} __finally {")) << Text;
  // The address the clause came from stays beside the code.
  EXPECT_TRUE(has(Text, "/* finally handler @ 0x")) << Text;
  EXPECT_TRUE(has(Text, "+ 2")) << Text;
  const size_t Finally = Text.find("__finally");
  ASSERT_NE(Finally, std::string::npos) << Text;
  EXPECT_GT(Text.find("+ 2"), Finally) << Text;
  EXPECT_LT(Text.find("+ 1"), Finally) << Text;
  // C runs the clause: nothing calls it, and the handler's `ret` is its end.
  EXPECT_FALSE(has(Text, "sub_")) << Text;
  EXPECT_FALSE(has(Text, "return ")) << Text;
  EXPECT_FALSE(has(Text, "unstructured SEH region")) << Text;
  // The frame's upkeep says nothing C does not.
  EXPECT_FALSE(has(Text, "stack_storage")) << Text;
  EXPECT_FALSE(has(Text, "unknown register")) << Text;
}

TEST(X86SEHDisplay, TheFlagClearedBeforeTheCallIsClearedInTheTry) {
  const std::string Text = decompileGuarded(makeFinally(/*ClearsFlag=*/true));
  const size_t Finally = Text.find("__finally");
  ASSERT_NE(Finally, std::string::npos) << Text;
  // The machine clears it before it runs the body: C's `__finally` runs at the
  // end of the `__try`, so the clearing belongs there.
  const size_t Cleared = Text.rfind(" = 0;", Finally);
  EXPECT_NE(Cleared, std::string::npos) << Text;
  EXPECT_EQ(count(Text, " = 0;"), 1u) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
}

/// `*arg0 += 1`
void addOne(Frame &F) { F.addToArgument(1); }

// __try { <guarded> } __except (<filter>) { *arg0 += 4; }
template <typename FilterFn>
BinaryImage makeExcept(FilterFn EmitFilter,
                       void (*EmitGuarded)(Frame &) = addOne) {
  Frame F;
  F.prologue();
  F.level(0);
  EmitGuarded(F);
  F.level(-1);
  const size_t ToEnd = F.jumpForward();
  const va_t Filter = F.here();
  EmitFilter(F);
  const va_t Handler = F.here();
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.addToArgument(4);
  F.level(-1);
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, Filter, Handler);
  return F.build();
}

TEST(X86SEHDisplay, AFilterReturnsToTheDispatcherInsideAFinallyScope) {
  Frame F;
  F.prologue();
  F.level(0);
  F.level(1);
  F.addToArgument(1);
  F.level(0);
  const size_t Normal = F.jumpForward();
  const va_t Filter = F.here();
  F.bytes({0xb8, 1, 0, 0, 0, 0xc3}); // mov eax, 1; ret
  const va_t Handler = F.here();
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.addToArgument(4);
  F.landJump(Normal);
  F.level(-1);
  const size_t ToBody = F.callForward();
  const size_t End = F.jumpForward();
  const va_t Body = F.here();
  F.landCall(ToBody);
  F.addToArgument(2);
  F.bytes({0xc3});
  F.landJump(End);
  F.epilogue();
  F.scope(-1, 0, Body);
  F.scope(0, Filter, Handler);
  const auto Text = decompileGuarded(F.build());
  ASSERT_EQ(count(Text, "__try {"), 2u) << Text;
  const auto Except = Text.find("} __except (");
  const auto Finally = Text.find("} __finally {");
  ASSERT_NE(Except, std::string::npos) << Text;
  ASSERT_NE(Finally, std::string::npos) << Text;
  EXPECT_LT(Text.find("+ 1"), Except) << Text;
  EXPECT_LT(Except, Text.find("+ 4")) << Text;
  EXPECT_LT(Text.find("+ 4"), Finally) << Text;
  EXPECT_EQ(count(Text, "+ 2"), 1u) << Text;
  EXPECT_LT(Finally, Text.find("+ 2")) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
  EXPECT_FALSE(has(Text, "unstructured SEH")) << Text;
}

TEST(X86SEHDisplay, ConstantFilterNamesItsDisposition) {
  const std::string Text = decompileGuarded(makeExcept([](Frame &F) {
    F.bytes({0xb8, 1, 0, 0, 0, 0xc3}); // mov eax, 1; ret
  }));
  EXPECT_TRUE(has(Text, "__except (EXCEPTION_EXECUTE_HANDLER)")) << Text;
  // The arm reads the frame through the stack pointer it restores.
  EXPECT_TRUE(has(Text, "+ 4")) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
  EXPECT_FALSE(has(Text, "stack_storage")) << Text;
  EXPECT_FALSE(has(Text, "unknown register")) << Text;
}

TEST(X86SEHDisplay, OnlyPrivateRealignedLocalsMoveIntoTheDisplayFrame) {
  enum Change {
    None,
    ParentByte,
    StackByte,
    CrossesParent,
    Outside,
    Address,
    WrongReload,
    IncomingAlias,
    InstallerAlias,
    PartialOverwrite,
    Overwritten,
    FilterByte,
    Index,
    RegisterCall,
    StackCall,
    CalleeBase,
    CalleeParent,
    MissingArgument,
    PartialArgument,
    PastArgument,
    FilterAlias,
    FilterCall,
    ShortFilter,
    OverreadFilter,
    FilterLocalBase,
    FilterInstallerAlias,
    FilterReused,
    FilterSaved,
    FilterSavedByte,
    FilterSavedPartial,
    FilterSavedReused,
    FilterReturnsBase,
    FilterReturnsSaved,
    Borrow,
    FramedBorrow,
    WrongWord,
    BorrowParent,
    ReadParent,
    WriteParent,
    IndexedByte,
    StoreAddress,
    ReturnAddress,
    CallerRegister,
    ByteArgument,
    PushedBorrow,
    ReservedBorrow,
    TruncatedBase,
    AbsentCleanup,
    CalleeReadsCarrier,
    ReadUpperSlot,
    WriteElsewhere,
    BadAdjustment,
    LiveAdjustment,
    BorrowRecord,
    ShortPointer,
    WrongPointer,
    ReturnedPointer,
    ReadArgumentAgain,
    FilterReadsArgument,
    OldRegister,
    AliasArgument,
    Count
  };
  for (int I = None; I < Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    const va_t Definition = F.alignedPrologue();
    if (Edit == Overwritten)
      F.bytes({0xba, 5, 0, 0, 0}); // mov edx,5
    if (Edit == PartialOverwrite)
      F.bytes({0xb2, 5}); // mov dl,5
    if (Edit == InstallerAlias || Edit == PartialOverwrite ||
        Edit == Overwritten)
      F.bytes({0x89, 0x56, 8}); // mov [esi+8],edx
    F.bytes({0x8b, 0x45, uint8_t(Edit == IncomingAlias ? -60 : 8)});
    F.bytes({0x89, 0x46, uint8_t(Edit == CrossesParent ? 21 : 8)});
    if (Edit == ParentByte || Edit == StackByte || Edit == Outside)
      F.bytes({0xc6, 0x46,
               uint8_t(Edit == ParentByte  ? 27
                       : Edit == StackByte ? 29
                                           : 56),
               0});
    if (Edit == Address)
      F.bytes({0x8d, 0x46, 8}); // lea eax,[esi+8]
    if (Edit == Index)
      F.bytes({0x89, 0x04, 0x0e}); // mov [esi+ecx],eax
    F.alignedLevel(0);
    std::optional<size_t> Leaf;
    const bool InBody = Edit >= PushedBorrow;
    if (Edit == PushedBorrow || Edit == BadAdjustment ||
        Edit == LiveAdjustment || Edit == ReturnedPointer ||
        Edit == TruncatedBase || Edit == AbsentCleanup) {
      if (Edit == TruncatedBase)
        F.bytes({0x0f, 0xb7, 0xc6}); // movzx eax,si
      else
        F.bytes({0x89, 0xf0}); // mov eax,esi
      F.bytes({0x50});
      Leaf = F.callForward();
      if (Edit != AbsentCleanup)
        F.bytes({0x83, 0xc4, uint8_t(Edit == BadAdjustment ? 8 : 4)});
      if (Edit == LiveAdjustment)
        F.bytes({0x0f, 0x94, 0xc2}); // sete dl
    } else if (InBody) {
      const uint8_t Target = Edit == BorrowRecord    ? 36
                             : Edit == AliasArgument ? 0
                                                     : 8;
      F.bytes({0x89, 0xe0, 0x8d, 0x4e, Target}); // mov eax,esp; lea ecx,[esi+k]
      if (Edit == WriteElsewhere)
        F.bytes({0x89, 0x48, 4}); // mov [eax+4],ecx
      else
        F.bytes({uint8_t(Edit == ShortPointer ? 0x88 : 0x89),
                 uint8_t(Edit == WrongPointer ? 0x10 : 0x08)}); // mov [eax],ecx
      Leaf = F.callForward();
      if (Edit == ReadArgumentAgain)
        F.bytes({0x8b, 0x16}); // mov edx,[esi]
      if (Edit == ReadUpperSlot)
        F.bytes({0x0f, 0xb6, 0x56, 3}); // movzx edx,byte [esi+3]
      if (Edit == OldRegister)
        F.bytes({0x89, 0x4e, 16}); // mov [esi+16],ecx
    } else if (Edit == RegisterCall || Edit == CalleeBase) {
      F.bytes({0x8b, 0x4d, 8}); // mov ecx,[ebp+8]
      Leaf = F.callForward();
    } else if (Edit == StackCall || Edit == CalleeParent ||
               Edit == MissingArgument || Edit == PartialArgument ||
               Edit == PastArgument) {
      F.bytes({0x8b, 0x4d, 8, 0x89, 0xe0}); // mov ecx,[ebp+8]; mov eax,esp
      if (Edit != MissingArgument)
        F.bytes({uint8_t(Edit == PartialArgument ? 0x88 : 0x89), 0x08});
      Leaf = F.callForward();
    }
    const auto Handler = F.alignedEpilogue(Edit == WrongReload ? 20 : 24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0x8b, 0x4d, 0, 0xc6, 0x41,
             uint8_t((Edit == FilterByte ? 25 : 9) - 52), 0xee});
    if (Edit == FilterLocalBase)
      F.bytes({0x89, 0x71, uint8_t(8 - 52)}); // mov [ecx-44],esi
    if (Edit == FilterReused)
      F.bytes({0xba, 1, 0, 0, 0}); // mov edx,1
    if (Edit == FilterInstallerAlias || Edit == FilterReused)
      F.bytes({0x89, 0x51, uint8_t(8 - 52)}); // mov [ecx-44],edx
    if (Edit == FilterAlias)
      F.bytes({0x88, 0x49, uint8_t(9 - 52)}); // mov [ecx-43],cl
    if (Edit == FilterSaved || Edit == FilterSavedByte ||
        Edit == FilterSavedPartial || Edit == FilterSavedReused) {
      F.bytes({0x56}); // push esi
      if (Edit == FilterSavedByte)
        F.bytes({0x0f, 0xb6, 0x14, 0x24}); // movzx edx,byte [esp]
      if (Edit == FilterSavedPartial)
        F.bytes({0xc6, 0x04, 0x24, 3}); // mov byte [esp],3
      if (Edit == FilterSavedReused)
        F.bytes({0xc7, 0x04, 0x24, 3, 0, 0, 0}); // mov dword [esp],3
      if (Edit == FilterSavedPartial || Edit == FilterSavedReused)
        F.bytes({0x8b, 0x14, 0x24}); // mov edx,[esp]
      if (Edit != FilterSaved)
        F.bytes({0x89, 0x51, uint8_t(8 - 52)}); // mov [ecx-44],edx
      F.bytes({uint8_t(Edit == FilterSavedReused ? 0x5a : 0x5e)});
    }
    if (Edit == FilterReadsArgument)
      F.bytes({0x8b, 0x51, uint8_t(-52)}); // mov edx,[ecx-52]
    const bool ByAddress = Edit >= Borrow;
    if (ByAddress && !InBody) {
      const int Base = Edit == BorrowParent ? 24 : 8;
      F.bytes({0x8d, 0x41, uint8_t(Base - 52)}); // lea eax,[ecx+disp8]
      if (Edit == ByteArgument)
        F.bytes({0x83, 0xec, 4, 0x88, 0x04, 0x24}); // sub esp,4; mov [esp],al
      else
        F.bytes({0x50}); // push eax
      Leaf = F.callForward();
      F.bytes({0x83, 0xc4, 4});
    } else if (Edit == FilterCall || Edit == ShortFilter ||
               Edit == OverreadFilter) {
      if (Edit != ShortFilter)
        F.bytes({0x6a, 2});
      F.bytes({0x6a, 1});
      Leaf = F.callForward();
      F.bytes({0x83, 0xc4, uint8_t(Edit == ShortFilter ? 4 : 8)});
    } else if (Edit == FilterReturnsBase)
      F.bytes({0x89, 0xc8}); // mov eax,ecx
    else if (Edit != FilterReturnsSaved)
      F.bytes({0xb8, 1, 0, 0, 0});
    F.bytes({0x5d, 0xc3});
    if (Leaf) {
      F.landCall(*Leaf);
      if (ByAddress) {
        if (Edit == FramedBorrow)
          F.bytes({0x55, 0x89, 0xe5, 0x8b, 0x45, 8}); // mov eax,[ebp+8]
        else
          F.bytes({0x8b, 0x44, 0x24, uint8_t(Edit == WrongWord ? 8 : 4)});
        if (Edit == IndexedByte)
          F.bytes({0x0f, 0xb6, 0x0c, 0x08}); // movzx ecx,byte [eax+ecx]
        else if (Edit != CallerRegister && Edit != CalleeReadsCarrier)
          F.bytes({0x0f, 0xb6, 0x48, uint8_t(Edit == ReadParent ? 16 : 1)});
        if (Edit == StoreAddress)
          F.bytes({0x89, 0x40, 4}); // mov [eax+4],eax
        else
          F.bytes({0x88, 0x48, uint8_t(Edit == WriteParent ? 16 : 6)});
        if (Edit != ReturnAddress && Edit != ReturnedPointer)
          F.bytes({0xb8, 1, 0, 0, 0});
        if (Edit == FramedBorrow)
          F.bytes({0x5d});
        F.bytes({0xc3});
      } else if (Edit == RegisterCall)
        F.bytes({0x8b, 0x01, 0xc3}); // mov eax,[ecx]; ret
      else if (Edit == CalleeBase)
        F.bytes({0x89, 0xf0, 0xc3}); // mov eax,esi; ret
      else {
        const uint8_t At =
            Edit == CalleeParent     ? 0
            : Edit == OverreadFilter ? 16
            : Edit == PastArgument || Edit == FilterCall || Edit == ShortFilter
                ? 12
                : 8;
        F.bytes({0x55, 0x89, 0xe5, 0x8b, 0x45, At, 0x5d, 0xc3});
      }
    }
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.ExceptionMetadata && Low.ExceptionMetadata->Registration);
    const bool Safe =
        Edit == None || Edit == Overwritten || Edit == RegisterCall ||
        Edit == StackCall || Edit == FilterCall || Edit == FilterReused ||
        Edit == FilterSaved || Edit == FilterSavedReused || Edit == Borrow ||
        Edit == FramedBorrow || Edit == PushedBorrow || Edit == ReservedBorrow;
    const auto &Chain = *Low.ExceptionMetadata->Registration;
    EXPECT_EQ(Chain.RealignedFrame.has_value(), !Safe);
    EXPECT_EQ(Chain.RegistrationOffset, Safe ? -32 : -16);
    EXPECT_EQ(Chain.TryLevelOffset, Safe ? -20 : -4);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &Display = Low.RegistrationStates->Display;
    EXPECT_EQ(Display.has_value(), Safe);
    CFGBuilder Native;
    auto Physical = Native.build(Image, Dec, kText);
    ASSERT_TRUE(Physical.ExceptionMetadata &&
                Physical.ExceptionMetadata->Registration);
    const auto &Original = *Physical.ExceptionMetadata->Registration;
    ASSERT_TRUE(Original.RealignedFrame);
    EXPECT_EQ(Original.RegistrationOffset, -16);
    EXPECT_EQ(Original.TryLevelOffset, -4);
    EXPECT_FALSE(Physical.RegistrationStates &&
                 Physical.RegistrationStates->Display);
    if (Display) {
      EXPECT_EQ(Display->FrameFromEntry, -4);
      EXPECT_EQ(Display->StackFromEntry, -72);
      EXPECT_EQ(Display->RecordFromFrame, -32);
      EXPECT_TRUE(Display->FrameWrites.count(-59));
      EXPECT_TRUE(Display->FrameReads.count(-59));
      if (ByAddress) {
        const int Base = Edit == PushedBorrow ? -68 : -60;
        EXPECT_TRUE(Display->FrameAddressesTaken.count(Base));
        EXPECT_TRUE(Display->FrameReads.count(Base + 1));
        EXPECT_TRUE(Display->FrameWrites.count(Base + 6));
        EXPECT_FALSE(Display->FrameWrites.count(Base + 5));
      }
    } else {
      const auto *Block = Low.blockFor(Definition);
      ASSERT_TRUE(Block);
      EXPECT_TRUE(llvm::any_of(Block->Ops, [&](const LowOp &Op) {
        return Op.Addr == Definition && Op.Opcode == NdOp::COPY &&
               Op.Output == NdVar::reg(x86reg::RSI, 4) && Op.NumInputs == 1 &&
               Op.Inputs[0] == NdVar::reg(x86reg::RSP, 4);
      }));
    }
  }
}

/// Load a byte through the second pointer and update the first word.
void copyParentByte(Frame &F, uint8_t Slot, uint8_t Offset) {
  F.bytes({0x8b, 0x44, 0x24, Slot});   // mov eax,[esp+Slot]
  F.bytes({0x0f, 0xb6, 0x48, Offset}); // movzx ecx,byte [eax+Offset]
  F.bytes({0x8b, 0x44, 0x24, 4, 0x88, 0x48, 6, 0xb8, 1, 0, 0, 0, 0xc3});
}

/// Check access positions in EBP coordinates. The aligned area begins
/// below three saved registers and 56 bytes of local storage.
void expectBorrowedWords(const BinaryImage &Image, va_t Call, bool Safe,
                         int Destination, int Source) {
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Image));
  CFGBuilder Builder;
  Builder.setAnalysisRecoveryEnabled(true);
  const auto Low = Builder.build(Image, Dec, kText);
  ASSERT_TRUE(Low.ExceptionMetadata && Low.ExceptionMetadata->Registration);
  ASSERT_TRUE(Low.RegistrationStates);
  const auto &View = Low.RegistrationStates->Display;
  EXPECT_EQ(View.has_value(), Safe);
  EXPECT_EQ(Low.ExceptionMetadata->Registration->RealignedFrame.has_value(),
            !Safe);
  if (!View)
    return;
  const int Dst = Destination - 68;
  const int Src = Source - 68;
  EXPECT_TRUE(View->FrameAddressesTaken.count(Dst));
  EXPECT_TRUE(View->FrameAddressesTaken.count(Src));
  ASSERT_TRUE(View->FrameReads.count(Src + 4));
  ASSERT_TRUE(View->FrameWrites.count(Dst + 6));
  EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(Src + 4), Call));
  EXPECT_TRUE(llvm::is_contained(View->FrameWrites.at(Dst + 6), Call));
}

TEST(X86SEHDisplay, APrivatePointerCanSurviveTheProtectedCall) {
  enum Change {
    ThroughAX,
    ThroughCX,
    ReadWord,
    SeparateFilter,
    Late,
    Split,
    Retarget,
    PartialRead,
    Escapes,
    IntoParent,
    IntoSlot,
    IntoRecord,
    ReadAsNumber,
    StaleSource,
    StaleReload,
    CallReadsCX,
    HandlerReadsAX,
    HandlerReadsCX,
    FilterOverlap,
    CrossesSlot,
    WrongBase,
    Unused,
    Count
  };
  for (int I = ThroughAX; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    if (Edit == Late)
      F.alignedLevel(0);
    const auto Target = Edit == IntoParent ? 20 : Edit == IntoSlot ? 2 : 8;
    F.bytes({0x8d, 0x46, uint8_t(Target)}); // lea eax,[esi+target]
    const auto Save = F.here();
    F.bytes({0x89, 0x46, uint8_t(Edit == IntoRecord ? 36 : 4)});
    if (Edit == StaleSource)
      F.bytes({0x88, 0x46, 12}); // mov [esi+12],al
    if (Edit != Late)
      F.alignedLevel(0);
    F.bytes({0xb8, 1, 0, 0, 0});
    if (Edit == Split)
      F.bytes({0xc6, 0x46, 7, 0}); // mov byte ptr [esi+7],0
    if (Edit == Retarget)
      F.bytes({0xc7, 0x46, 4, 0, 0, 0, 0});
    if (Edit == PartialRead)
      F.bytes({0x8a, 0x46, 5}); // mov al,[esi+5]
    if (Edit == ReadAsNumber)
      F.bytes({0x8b, 0x46, 4, 0x85, 0xc0}); // mov eax,[esi+4]; test eax,eax
    auto Leaf = F.callForward();
    const auto Reload = F.here();
    const bool ViaCX =
        Edit == ThroughCX || Edit == CallReadsCX || Edit == HandlerReadsCX;
    if (Edit != Unused)
      F.bytes({0x8b, uint8_t(ViaCX ? 0x4e : 0x46), 4});
    const auto Access = F.here();
    if (Edit == Escapes)
      F.bytes({0x89, 0x46, 12}); // mov [esi+12],eax
    else if (Edit == ReadWord)
      F.bytes({0x8b, 0x40, 4}); // mov eax,[eax+4]
    else if (Edit == CrossesSlot)
      F.bytes({0x8b, 0x40, 0xff}); // mov eax,[eax-1]
    else if (Edit == WrongBase)
      F.bytes({0xc6, 0x41, 4, 11}); // mov byte ptr [ecx+4],11
    else if (Edit != Unused)
      F.bytes({0xc6, uint8_t(ViaCX ? 0x41 : 0x40), 4, 11});
    if (Edit == StaleReload)
      F.bytes({0x88, 0x46, 12});
    std::optional<size_t> Again;
    if (Edit == CallReadsCX)
      Again = F.callForward();
    va_t Handler;
    if (Edit == HandlerReadsAX)
      Handler = F.alignedEpilogue(24, {0x89, 0x46, 12}); // mov [esi+12],eax
    else if (Edit == HandlerReadsCX)
      Handler = F.alignedEpilogue(24, {0x89, 0x4e, 12}); // mov [esi+12],ecx
    else
      Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5});
    if (Edit == FilterOverlap || Edit == SeparateFilter) {
      F.bytes({0x8b, 0x4d, 0}); // mov ecx,[ebp]
      F.bytes(
          {0xc6, 0x41, uint8_t((Edit == FilterOverlap ? 7 : 9) - 52), 0xee});
    }
    F.bytes({0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Leaf);
    F.bytes({0xb8, 11, 0, 0, 0, 0xc3});
    if (Again) {
      F.landCall(*Again);
      F.bytes({0x89, 0xc8, 0xc3}); // mov eax,ecx; ret
    }
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == ThroughAX || Edit == ThroughCX ||
                                    Edit == ReadWord || Edit == SeparateFilter);
    if (View) {
      for (int Offset = -64; Offset != -60; ++Offset) {
        ASSERT_TRUE(View->FrameWrites.count(Offset));
        EXPECT_TRUE(llvm::is_contained(View->FrameWrites.at(Offset), Save));
        ASSERT_TRUE(View->FrameReads.count(Offset));
        EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(Offset), Reload));
      }
      const auto &Refs =
          Edit == ReadWord ? View->FrameReads : View->FrameWrites;
      const int End = Edit == ReadWord ? -52 : -55;
      for (int Offset = -56; Offset != End; ++Offset) {
        ASSERT_TRUE(Refs.count(Offset));
        EXPECT_TRUE(llvm::is_contained(Refs.at(Offset), Access));
      }
    }
  }
}

TEST(X86SEHDisplay, AProtectedCallCanReplaceAPrivatePointer) {
  enum Change {
    Replace,
    Swapped,
    DeadCX,
    Truncate,
    PartialStore,
    OtherSlot,
    IntoSlot,
    SpillParent,
    SpillReturn,
    ReadBefore,
    ReadAfter,
    Duplicate,
    ThroughDX,
    LiveCX,
    HandlerCX,
    CrossParent,
    ToSlot,
    Count
  };
  for (int I = Replace; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.bytes({0x8d, 0x46, 8, 0x89, 0x46, 4}); // save &first in [esi+4]
    F.alignedLevel(0);
    const uint8_t Target = Edit == IntoSlot      ? 4
                           : Edit == CrossParent ? 22
                           : Edit == ToSlot      ? 2
                                                 : 16;
    F.bytes({0x8d, 0x46, Target}); // lea eax,[esi+target]
    F.bytes({0x8d, 0x4e, uint8_t(Edit == OtherSlot ? 12 : 4)});
    if (Edit == Swapped)
      F.bytes({0x51, 0x50});
    else
      F.bytes({0x50, 0x51});
    const auto Call = F.here();
    auto Leaf = F.callForward();
    F.bytes({0x83, 0xc4, 8});
    if (Edit == LiveCX)
      F.bytes({0x89, 0x4e, 12}); // mov [esi+12],ecx
    if (Edit == DeadCX)
      F.bytes({0xb9, 0, 0, 0, 0, 0x89, 0x4e, 12});
    F.bytes({0x8b, 0x46, 4}); // mov eax,[esi+4]
    const auto Access = F.here();
    F.bytes({0xc6, 0x40, 2, 11}); // mov byte ptr [eax+2],11
    const auto Handler =
        Edit == HandlerCX
            ? F.alignedEpilogue(24, {0x89, 0x4e, 12})
            : F.alignedEpilogue(24, {0x8b, 0x46, 4, 0xc6, 0x40, 3, 42});
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Leaf);
    F.bytes({0x8b, 0x44, 0x24, uint8_t(Edit == Swapped ? 4 : 8)});
    F.bytes({0x8b, 0x4c, 0x24, uint8_t(Edit == Swapped ? 8 : 4)});
    if (Edit == Truncate)
      F.bytes({0xb0, 0}); // mov al,0
    if (Edit == ReadBefore)
      F.bytes({0x8b, 0x11}); // mov edx,[ecx]
    if (Edit == ThroughDX)
      F.bytes({0x89, 0xc2}); // mov edx,eax
    F.bytes(
        {uint8_t(Edit == PartialStore ? 0x88 : 0x89), 0x01}); // mov [ecx],eax
    if (Edit == Duplicate)
      F.bytes({0x89, 0x01});
    if (Edit == ReadAfter)
      F.bytes({0x8b, 0x11});
    if (Edit == SpillParent)
      F.bytes({0x89, 0x48, 4}); // mov [eax+4],ecx
    if (Edit != SpillReturn)
      F.bytes({0xb8, 1, 0, 0, 0});
    F.bytes({0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(),
              Edit == Replace || Edit == Swapped || Edit == DeadCX);
    if (!View)
      continue;
    const auto &Writes = View->FrameWrites;
    for (int Offset = -64; Offset != -60; ++Offset) {
      ASSERT_TRUE(Writes.count(Offset));
      EXPECT_TRUE(llvm::is_contained(Writes.at(Offset), Call));
    }
    for (int Offset : {-60, -52}) {
      ASSERT_TRUE(Writes.count(Offset + 2));
      EXPECT_TRUE(llvm::is_contained(Writes.at(Offset + 2), Access));
      ASSERT_TRUE(Writes.count(Offset + 3));
      EXPECT_TRUE(llvm::is_contained(Writes.at(Offset + 3), Handler + 12));
    }
  }
}

TEST(X86SEHDisplay, AReplacementMayKeepTheOriginalTarget) {
  enum Change {
    Select,
    StaleFlags,
    EarlierRead,
    PartialAX,
    WrongSource,
    PartialChoice,
    Leak,
    OnOriginal,
    Spill,
    Reversed,
    Omit,
    ShortStore,
    OtherSlot,
    ThirdTarget,
    ReloadByte,
    Overwrite,
    EarlierOverlap,
    HandlerRead,
    Outgoing,
    Borrowed,
    Count
  };
  for (int I = Select; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.bytes({0x8d, 0x46, 8, 0x89, 0x46, 12}); // save &first
    if (Edit == EarlierOverlap)
      F.bytes({0x8a, 0x4e, 21});
    F.alignedLevel(0);
    if (Edit < Spill) {
      if (Edit == EarlierRead)
        F.bytes({0x89, 0x46, 20});
      if (Edit == PartialAX)
        F.bytes({0xb0, 1});
      if (Edit != StaleFlags)
        F.bytes({0x83, 0x7d, 8, 0}); // cmp arg,0
      F.bytes({0x8d, 0x4e, 16});     // lea ecx,[esi+16]
      if (Edit == PartialChoice)
        F.bytes({0x66});
      F.bytes({0x0f, 0x44, uint8_t(Edit == WrongSource ? 0xc2 : 0xc1)});
      if (Edit == Leak)
        F.bytes({0x89, 0x46, 20});
      F.bytes({0x8d, 0x4e, 12, 0x50, 0x51});
    } else {
      const uint8_t Temp = Edit == Outgoing ? 4 : 20;
      F.bytes({0x8b, 0x45, 8, 0x85, 0xc0});
      auto Else = F.jumpForward();
      F.Text[Else - 1] = 0x74;
      if (Edit != Omit)
        F.bytes({0x8d, 0x46,
                 uint8_t(Edit == Reversed      ? 16
                         : Edit == ThirdTarget ? 9
                                               : 8),
                 0x89, 0x46, Temp});
      auto Join = F.jumpForward();
      F.landJump(Else);
      F.bytes({0x8d, 0x46, uint8_t(Edit == Reversed ? 8 : 16),
               uint8_t(Edit == ShortStore ? 0x88 : 0x89), 0x46,
               uint8_t(Edit == OtherSlot ? 4 : Temp)});
      auto Fall = F.jumpForward();
      F.landJump(Join);
      F.landJump(Fall);
      if (Edit == Overwrite)
        F.bytes({0xc6, 0x46, 21, 0});
      F.bytes({uint8_t(Edit == ReloadByte ? 0x8a : 0x8b), 0x4e, Temp});
      F.bytes({0x89, 0xe0, 0x89, 0x48, 4, 0x8d, 0x4e, 12, 0x89, 0x08});
    }
    const auto Call = F.here();
    const auto Leaf = F.callForward();
    if (Edit < Spill)
      F.bytes({0x83, 0xc4, 8});
    F.bytes({0x8b, 0x46, 12, 0xc6, 0x40, 2, 11});
    const auto Handler =
        Edit == HandlerRead
            ? F.alignedEpilogue(24, {0x8b, 0x46, 20})
            : F.alignedEpilogue(24, {0x8b, 0x46, 12, 0xc6, 0x40, 3, 42});
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Leaf);
    F.bytes({0x8b, 0x44, 0x24, 8, 0x8b, 0x4c, 0x24, 4});
    // With +4 only the original target would overwrite the pointer.
    F.bytes({0xc6, 0x40, uint8_t(Edit == OnOriginal ? 4 : 1), 9});
    if (Edit == Borrowed)
      F.bytes(
          {0xc6, 0x41, 9, 9}); // write to the spill through the slot argument
    F.bytes({0x89, 0x01, 0xb8, 1, 0, 0, 0, 0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(),
              Edit == Select || Edit == Spill || Edit == Reversed);
    if (!View)
      continue;
    const auto &Writes = View->FrameWrites;
    for (int Target : {-60, -52}) {
      EXPECT_TRUE(View->FrameAddressesTaken.count(Target));
      ASSERT_TRUE(Writes.count(Target + 1));
      EXPECT_TRUE(llvm::is_contained(Writes.at(Target + 1), Call));
      ASSERT_TRUE(Writes.count(Target + 3));
      EXPECT_TRUE(llvm::is_contained(Writes.at(Target + 3), Handler + 12));
    }
  }
}

TEST(X86SEHDisplay, AForwardedPairReturnsBothWordsAcrossAnIndirectCall) {
  enum Change {
    Constants,
    ThroughPointer,
    NoFixup,
    NoRelocation,
    RepeatedWord,
    PartialHigh,
    MissingHigh,
    ExtraRead,
    StackAddress,
    VolatileInput,
    BadCleanup,
    BadWrapperCleanup,
    ReadCX,
    LocalPointer,
    SwappedLoads,
    Count
  };
  for (int I = Constants; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(I);
    Frame F;
    F.alignedPrologue(true);
    F.alignedLevel(0);
    const bool Load =
        Edit == ThroughPointer || Edit == LocalPointer || Edit == SwappedLoads;
    if (Load)
      F.bytes({0x8B, uint8_t(Edit == LocalPointer ? 0x46 : 0x45), 8});
    F.bytes({0x68});
    const auto Field = F.here();
    emit32(F.Text, 0);
    if (Edit == SwappedLoads)
      F.bytes({0xFF, 0x30, 0xFF, 0x70, 4});
    else if (Load)
      F.bytes({0xFF, 0x70, 4, 0xFF, 0x30});
    else
      F.bytes({0x6A, 1, 0x6A, 2});
    const auto Wrapper = F.callForward();
    F.bytes({0x83, 0xC4, uint8_t(Edit == BadCleanup ? 8 : 12)});
    F.bytes({0x89, 0x46, 8, 0x89, uint8_t(Edit == ReadCX ? 0x4E : 0x56), 12});
    const auto Handler = F.alignedEpilogue(24, {}, {0x8B, 0x56, 12});
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xE5, 0xB8, 1, 0, 0, 0, 0x5D, 0xC3});

    F.landCall(Wrapper);
    // push high; push low; call [esp + 20]; add esp, 8
    F.bytes({0xFF, 0x74, 0x24, 8, 0xFF, 0x74, 0x24,
             uint8_t(Edit == RepeatedWord ? 12 : 8), 0xFF, 0x54, 0x24, 20, 0x83,
             0xC4, uint8_t(Edit == BadWrapperCleanup ? 4 : 8)});
    // add eax, 1; adc edx, 0; ret
    F.bytes({0x83, 0xC0, 1, 0x83, 0xD2, 0, 0xC3});
    const auto Entry = F.here();
    for (unsigned B = 0; B != 4; ++B)
      F.Text[Field - kText + B] = uint8_t(Entry >> (B * 8));
    F.bytes({0x8B, 0x44, 0x24, 4});
    if (Edit == PartialHigh)
      F.bytes({0xB2, 1});
    else if (Edit == StackAddress)
      F.bytes({0x89, 0xE2});
    else if (Edit == VolatileInput)
      F.bytes({0x89, 0xCA});
    else if (Edit != MissingHigh)
      F.bytes({0x8B, 0x54, 0x24, uint8_t(Edit == ExtraRead ? 12 : 8)});
    F.bytes({0xC3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    if (Edit != NoFixup)
      Image.BaseRelocations.push_back({Field, 3});
    if (Edit != NoRelocation)
      Image.CodeAddressRelocOperands[Field] = {Entry, Entry, 4, kText};
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    EXPECT_EQ(Low.RegistrationStates->Display.has_value(),
              Edit == Constants || Edit == ThroughPointer);
  }
}

TEST(X86SEHDisplay, AForwardedPairKeepsAlignedActivationsSeparate) {
  enum Change {
    BothAligned,
    SecondMask,
    ReadPadding,
    WritePadding,
    ReadBelowBP,
    WrongRestore,
    ObserveCX,
    Count
  };
  for (int I = BothAligned; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(I);
    Frame F;
    F.alignedPrologue(true);
    F.alignedLevel(0);
    F.bytes({0x68});
    const auto Field = F.here();
    emit32(F.Text, 0);
    F.bytes({0x6A, 1, 0x6A, 2});
    const auto Wrapper = F.callForward();
    F.bytes({0x83, 0xC4, 12, 0x89, 0x46, 8, 0x89, 0x56, 12});
    const auto Handler =
        Edit == ObserveCX
            ? F.alignedEpilogue(24, {0x89, 0x4E, 12}, {0x8B, 0x56, 12})
            : F.alignedEpilogue(24, {}, {0x8B, 0x56, 12});
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xE5, 0xB8, 1, 0, 0, 0, 0x5D, 0xC3});

    // Both activations align ESP independently. EBP still addresses
    // incoming arguments. The wrapper copies its outgoing ESP to ECX.
    const auto Enter = [&] {
      F.bytes({0x55, 0x89, 0xE5, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 8, 0x8B, 0x45, 8,
               0x8B, 0x55, 12});
    };
    F.landCall(Wrapper);
    Enter();
    F.bytes({0x89, 0xE1, 0x89, 0x51, 4,    0x89, 0x01, 0x8B, 0x45, 16,   0xFF,
             0xD0, 0x83, 0xC0, 1,    0x83, 0xD2, 0,    0x89, 0xEC, 0x5D, 0xC3});
    const auto Entry = F.here();
    for (unsigned B = 0; B != 4; ++B)
      F.Text[Field - kText + B] = uint8_t(Entry >> (B * 8));
    Enter();
    if (Edit == SecondMask)
      F.bytes({0x83, 0xE4, 0xF0});
    F.bytes({0x89, 0x04, 0x24, 0x89, 0x54, 0x24,
             uint8_t(Edit == WritePadding ? 8 : 4)});
    F.bytes({0x8B, 0x04, 0x24});
    if (Edit == ReadBelowBP)
      F.bytes({0x8B, 0x55, 0xFC});
    else
      F.bytes({0x8B, 0x54, 0x24, uint8_t(Edit == ReadPadding ? 8 : 4)});
    F.bytes({0x8D, 0x65, uint8_t(Edit == WrongRestore ? 0xFC : 0), 0x5D, 0xC3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Image.BaseRelocations.push_back({Field, 3});
    Image.CodeAddressRelocOperands[Field] = {Entry, Entry, 4, kText};
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    EXPECT_EQ(Low.RegistrationStates->Display.has_value(), Edit == BothAligned);
  }
}

TEST(X86SEHDisplay, AForwardedPairCanUseReservedOutgoingWords) {
  enum Change {
    FromArgument,
    FromConstants,
    MissingHigh,
    DuplicateLow,
    Overlap,
    ReadSpill,
    ReadArgument,
    SpillIntoArguments,
    WrongPointer,
    WrongLoad,
    MissingFixup,
    ObserveFlags,
    Count
  };
  for (int I = FromArgument; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(I);
    Frame F;
    F.alignedPrologue(true);
    F.alignedLevel(0);
    if (Edit != FromConstants) {
      F.bytes({0x8B, uint8_t(Edit == WrongPointer ? 0x46 : 0x45), 8});
      F.bytes({0x8B, 0x08, 0x8B, 0x50, uint8_t(Edit == WrongLoad ? 8 : 4)});
    }
    // EAX names the reserved words. Its spill must stay private and dead.
    F.bytes(
        {0x89, 0xE0, 0x89, 0x46, uint8_t(Edit == SpillIntoArguments ? 4 : 12)});
    if (Edit == FromConstants)
      F.bytes({0xC7, 0x40, 4, 1, 0, 0, 0, 0xC7, 0, 2, 0, 0, 0});
    else {
      if (Edit != MissingHigh)
        F.bytes({0x89, uint8_t(Edit == DuplicateLow ? 0x48 : 0x50),
                 uint8_t(Edit == Overlap ? 2 : 4)});
      F.bytes({0x89, 0x08});
    }
    F.bytes({0xC7, 0x40, 8});
    const auto Field = F.here();
    emit32(F.Text, 0);
    const auto Site = F.here();
    const auto Wrapper = F.callForward();
    if (Edit == ObserveFlags)
      F.bytes({0x83, 0xD0, 0});
    F.bytes({0x89, 0x46, 16, 0x89, 0x56, 20});
    const auto Handler =
        F.alignedEpilogue(24,
                          {0x8B, 0x4E,
                           uint8_t(Edit == ReadSpill      ? 12
                                   : Edit == ReadArgument ? 4
                                                          : 16)},
                          {0x8B, 0x56, 20}, 16);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xE5, 0xB8, 1, 0, 0, 0, 0x5D, 0xC3});
    F.landCall(Wrapper);
    F.bytes({0xFF, 0x74, 0x24, 8, 0xFF, 0x74, 0x24, 8,    0xFF, 0x54, 0x24,
             20,   0x83, 0xC4, 8, 0x83, 0xC0, 1,    0x83, 0xD2, 0,    0xC3});
    const auto Entry = F.here();
    for (unsigned B = 0; B != 4; ++B)
      F.Text[Field - kText + B] = uint8_t(Entry >> (B * 8));
    F.bytes({0x8B, 0x44, 0x24, 4, 0x8B, 0x54, 0x24, 8, 0xC3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    if (Edit != MissingFixup)
      Image.BaseRelocations.push_back({Field, 3});
    Image.CodeAddressRelocOperands[Field] = {Entry, Entry, 4, kText};
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == FromArgument || Edit == FromConstants);
    if (!View)
      continue;
    ASSERT_EQ(View->PrivateStackCalls.size(), 1u);
    const auto &[Call, Args] = *View->PrivateStackCalls.begin();
    EXPECT_EQ(Call.first, Site);
    EXPECT_EQ(Args.Stores.size(), 3u);
  }
}

TEST(X86SEHDisplay, AWrapperCallsOnlyTheCallbackGivenAtThisSite) {
  enum Change {
    ThroughStack,
    ThroughRegister,
    ReturnsReplacement,
    SavedBP,
    NoRelocation,
    NoFixup,
    WrongTarget,
    ShortFixup,
    ReadStackInHandler,
    ReadOldInHandler,
    Outside,
    ReplaceTwice,
    WrongField,
    WrongEntry,
    WrongWord,
    SwapInputs,
    PassAddressTwice,
    Overwrite,
    Escape,
    IntoSlot,
    IntoSlotViaResult,
    InteriorResult,
    WrongResult,
    WrongPop,
    ReadAfterPop,
    ReadParent,
    MissRestore,
    ExtraCall,
    LeakRegister,
    ObserveFlags,
    FlagResult,
    OldHighBytes,
    Revisit,
    Count
  };
  for (int I = ThroughStack; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(I);
    Frame F;
    F.alignedPrologue(true);
    F.bytes({0x8d, 0x46, 16, 0x89, 0x46, 12}); // save &first
    F.alignedLevel(0);
    const auto Setup = F.here();
    F.bytes({0x8d, 0x46, 8, 0x8d, 0x4e, 12, 0x50, 0x51, 0x68});
    const auto Field = F.here();
    emit32(F.Text, 0);
    const auto Call = F.here();
    const auto Wrapper = F.callForward();
    F.bytes({0x83, 0xc4, 12});
    if (Edit == Revisit)
      F.bytes({0x85, 0xc0, 0x75, uint8_t(Setup - F.here() - 4)});
    va_t Handler;
    if (Edit == ReadStackInHandler || Edit == ReadOldInHandler)
      Handler = F.alignedEpilogue(
          24, {0x89, uint8_t(Edit == ReadStackInHandler ? 0x7e : 0x5e), 20},
          {0xba, 0, 0, 0, 0});
    else
      Handler = F.alignedEpilogue(24, {}, {0xba, 0, 0, 0, 0});
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});

    F.landCall(Wrapper);
    const bool BP = Edit == SavedBP;
    if (BP)
      F.bytes({0x55, 0x8b, 0x6c, 0x24, 12, 0x8b, 0x6d, 0}); // EBP = *Slot
    else
      F.bytes({0x53, 0x8b, 0x5c, 0x24, 12, 0x8b, 0x1b}); // EBX = *Slot
    if (Edit == ThroughRegister)
      F.bytes({0x8b, 0x44, 0x24, 8});
    if (Edit == Overwrite)
      F.bytes({0x89, 0x5c, 0x24, 8});
    F.bytes(
        {0xff, 0x74, 0x24, uint8_t(Edit == SwapInputs ? 12 : 16), 0xff, 0x74,
         0x24,
         uint8_t(Edit == SwapInputs || Edit == PassAddressTwice ? 20 : 16)});
    if (Edit == ThroughRegister)
      F.bytes({0xff, 0xd0});
    else
      F.bytes({0xff, 0x54, 0x24, uint8_t(Edit == WrongWord ? 20 : 16)});
    if (Edit == ExtraCall)
      F.bytes({0xff, 0x54, 0x24, 16});
    if (Edit == ObserveFlags)
      F.bytes({0x0f, 0x92, 0xc2, 0x88, 0x13}); // store carry
    F.bytes({0x83, 0xc4, 8, 0x8b, 0x4c, 0x24, 12, 0x8b, 0x09});
    if (Edit == ReadAfterPop)
      F.bytes({0x8b, 0x54, 0x24, 0xfc});
    if (Edit == LeakRegister)
      F.bytes({0x88, 0x13}); // DL still contains address bits
    F.bytes({0x80, 0x70, uint8_t(Edit == IntoSlotViaResult ? 4 : 2), 7, 0x80,
             0x71, 1, 18, 0x80, uint8_t(BP ? 0x75 : 0x73),
             uint8_t(Edit == Outside ? 8 : 7), 11});
    F.bytes({0x39, 0xc1, 0x0f, uint8_t(Edit == FlagResult ? 0x92 : 0x94),
             0xc0}); // cmp ecx,eax; sete al
    if (Edit != OldHighBytes)
      F.bytes({0x0f, 0xb6, 0xc0}); // movzx eax,al
    F.bytes({uint8_t(Edit == MissRestore ? 0x59 : BP ? 0x5d : 0x5b), 0xc3});

    const auto Entry = F.here();
    for (unsigned B = 0; B != 4; ++B)
      F.Text[Field - kText + B] = uint8_t(Entry >> (B * 8));
    F.bytes({0x8b, 0x54, 0x24, 4, 0x8b, 0x02, 0x8b, 0x4c, 0x24, 8});
    if (Edit == ReadStackInHandler)
      F.bytes({0x57, 0x89, 0xe7}); // EDI = ESP until the restoring pop
    if (Edit == Escape)
      F.bytes({0x89, 0x08});
    if (Edit == ReadParent)
      F.bytes({0x8b, 0x44, 0x24, 12});
    F.bytes({0xc6, 0x40, uint8_t(Edit == IntoSlot ? 0xfc : 5), 24, 0x89, 0x0a,
             0xc6, 0x41, 3, 51});
    if (Edit == ReadStackInHandler)
      F.bytes({0x5f});
    if (Edit == ReplaceTwice)
      F.bytes({0x89, 0x02});
    if (Edit == ReturnsReplacement || Edit == IntoSlotViaResult)
      F.bytes({0x89, 0xc8}); // return Next
    if (Edit == InteriorResult)
      F.bytes({0x8d, 0x41, 1}); // return Next + 1
    if (Edit == WrongResult)
      F.bytes({0x89, 0xd0}); // return Slot
    if (Edit == WrongPop)
      F.bytes({0xc2, 8, 0});
    else
      F.bytes({0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    if (Edit != NoFixup)
      Image.BaseRelocations.push_back({Field, 3});
    if (Edit != NoRelocation)
      Image.CodeAddressRelocOperands[Field + (Edit == WrongField)] = {
          Entry + (Edit == WrongEntry), Entry + (Edit == WrongTarget),
          uint8_t(Edit == ShortFixup ? 2 : 4), kText};
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit <= SavedBP);
    if (!View)
      continue;
    const int FieldAt = Edit == ReturnsReplacement ? -58 : -50;
    const int Other = Edit == ReturnsReplacement ? -50 : -58;
    for (const auto *Accesses : {&View->FrameReads, &View->FrameWrites}) {
      const auto It = Accesses->find(Other);
      EXPECT_TRUE(It == Accesses->end() ||
                  !llvm::is_contained(It->second, Call));
    }
    for (int At : {-56, -55, -54, -53, FieldAt, -59, -45}) {
      ASSERT_TRUE(View->FrameReads.count(At));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(At), Call));
    }
    for (int At : {-56, -55, -54, -53, -47, -57, FieldAt, -59, -45}) {
      ASSERT_TRUE(View->FrameWrites.count(At));
      EXPECT_TRUE(llvm::is_contained(View->FrameWrites.at(At), Call));
    }
  }
}

TEST(X86SEHDisplay, ASecondCallbackCanRestoreTheInitialTarget) {
  enum Change {
    Restore,
    Keep,
    OtherTarget,
    NoSecondFixup,
    OldWriteHitsSlot,
    ReadDX,
    ReadCX,
    Revisit,
    SavedPair,
    SwappedPair,
    ChangeBeforeMove,
    WrongMove,
    WrongSlot,
    ReadSaved,
    WriteLowByte,
    DifferentPaths,
    ClobberSaved,
    UseInHandler,
    UseAfterCall,
    WrongPush,
    MissingFixup,
    Count
  };
  for (int Edit = Restore; Edit != Count; ++Edit) {
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue(true);
    const bool Saved = Edit >= SavedPair;
    const uint8_t Target = Edit == SwappedPair ? 3 : 7; // EBX or EDI
    const uint8_t Slot = Edit == SwappedPair ? 7 : 3;
    if (Saved) {
      // Keep &first and &slot across the call. The argument selected
      // in EAX can instead be &second.
      const auto FromSI = uint8_t(0x46 + Target * 8);
      F.bytes({0x8d, FromSI, 16, 0x89, FromSI, 12});
      if (Edit == ChangeBeforeMove)
        F.bytes({0x66, 0xbf, 0, 0}); // mov di,0
      F.bytes({0x83, 0x7d, 8, 0, 0x8d, 0x4e, 8});
      F.bytes({0x89, uint8_t(Edit == WrongMove ? 0xd0 : 0xc0 + Target * 8),
               0x0f, 0x44, 0xc1}); // mov eax,reg; cmove eax,ecx
      F.bytes({0x8d, uint8_t(0x46 + Slot * 8),
               uint8_t(Edit == WrongSlot ? 20 : 12)});
    } else
      F.bytes({0x8d, 0x46, 16, 0x89, 0x46, 12}); // slot = &first
    const auto Push = [&](uint8_t Next) {
      if (Saved) {
        const uint8_t Original = Edit == WrongPush ? 1 : Target;
        F.bytes({uint8_t(Next == 8 ? 0x50 : 0x50 + Original),
                 uint8_t(0x50 + Slot), 0x68});
      } else
        F.bytes({0x8d, 0x46, Next, 0x8d, 0x4e, 12, 0x50, 0x51, 0x68});
      const auto Field = F.here();
      emit32(F.Text, 0);
      return Field;
    };
    const auto One = Push(8);
    const auto First = F.here();
    const auto A = F.callForward();
    F.bytes({0x83, 0xc4, 12});
    if (Edit == ReadDX || Edit == ReadCX)
      F.bytes({0x89, uint8_t(Edit == ReadDX ? 0x56 : 0x4e), 20});
    if (Edit == ReadSaved)
      F.bytes({0x89, 0x7e, 20});
    if (Edit == WriteLowByte)
      F.bytes({0xb3, 0}); // mov bl,0
    if (Edit == DifferentPaths)
      F.bytes({0x85, 0xc0, 0x74, 1, 0x90}); // one branch skips a nop
    F.alignedLevel(0);
    const auto Setup = F.here();
    const auto Two = Push(Edit == Keep ? 8 : Edit == OtherTarget ? 20 : 16);
    const auto Second = F.here();
    const auto B = F.callForward();
    F.bytes({0x83, 0xc4, 12});
    if (Edit == Revisit)
      F.bytes({0x85, 0xc0, 0x75, uint8_t(Setup - F.here() - 4)});
    if (Edit == UseAfterCall)
      F.bytes({0x89, 0x5e, 20});
    const auto Handler =
        Edit == UseInHandler
            ? F.alignedEpilogue(24, {0x89, 0x7e, 20}, {0xba, 0, 0, 0, 0})
            : F.alignedEpilogue(24, {}, {0xba, 0, 0, 0, 0});
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});

    F.landCall(A);
    F.landCall(B);
    F.bytes({0x53, 0x8b, 0x5c, 0x24, 12, 0x8b, 0x1b}); // EBX = *slot
    F.bytes({0xff, 0x74, 0x24, 16, 0xff, 0x74, 0x24, 16});
    F.bytes({0xff, 0x54, 0x24, 16, 0x83, 0xc4, 8});
    F.bytes({0x8b, 0x4c, 0x24, 12, 0x8b, 0x09}); // ECX = *slot
    F.bytes({0x80, 0x70, 2, 7, 0x80, 0x71, 1, 18});
    if (Edit == ClobberSaved)
      F.bytes({0xbf, 0, 0, 0, 0}); // the wrapper fails to preserve EDI
    F.bytes({0xb8, 1, 0, 0, 0, 0x5b, 0xc3});

    const auto Entry = F.here();
    for (auto Field : {One, Two})
      for (unsigned I = 0; I != 4; ++I)
        F.Text[Field - kText + I] = uint8_t(Entry >> (I * 8));
    F.bytes({0x8b, 0x54, 0x24, 4, 0x8b, 0x02, 0x8b, 0x4c, 0x24, 8});
    F.bytes({0xc6, 0x40, uint8_t(Edit == OldWriteHitsSlot ? 4 : 0), 24, 0x89,
             0x0a, 0xc6, 0x41, 3, 51, 0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    for (auto Field : {One, Two}) {
      if ((Edit != NoSecondFixup && Edit != MissingFixup) || Field != Two)
        Image.BaseRelocations.push_back({Field, 3});
      Image.CodeAddressRelocOperands[Field] = {Entry, Entry, 4, kText};
    }
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == Restore || Edit == Keep ||
                                    Edit == SavedPair || Edit == SwappedPair);
    if (!View)
      continue;
    const auto Has = [](const auto &Map, int Byte, va_t Call) {
      auto It = Map.find(Byte);
      return It != Map.end() && llvm::is_contained(It->second, Call);
    };
    for (auto Site : {First, Second})
      for (int At : {-56, -55, -54, -53}) {
        EXPECT_TRUE(Has(View->FrameReads, At, Site));
        EXPECT_TRUE(Has(View->FrameWrites, At, Site));
      }
    EXPECT_TRUE(Has(View->FrameWrites, -52, First));
    EXPECT_EQ(Has(View->FrameWrites, -49, First), Saved);
    EXPECT_FALSE(Has(View->FrameWrites, -60, First));
    EXPECT_TRUE(Has(View->FrameWrites, -60, Second));
    EXPECT_TRUE(Has(View->FrameReads, -58, Second));
    EXPECT_FALSE(Has(View->FrameReads, -58, First));
    EXPECT_TRUE(Has(View->FrameWrites, Edit == Keep ? -57 : -49, Second));
  }
}

TEST(X86SEHDisplay, ALeafCanKeepThePointerItReadBeforeReplacingIt) {
  enum Change {
    Original,
    After,
    Spilled,
    AcrossCall,
    Reserved,
    Flags,
    ReadInCall,
    ReadAfterCall,
    ReadInHandler,
    PartialDX,
    ReturnDX,
    ReadLate,
    SecondRead,
    IntoSlot,
    Escape,
    Unused,
    NoUpdate,
    ShortSpill,
    WrongOffset,
    Uninitialized,
    BadRestore,
    Retry,
    Count
  };
  for (int I = Original; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(I);
    Frame F;
    F.alignedPrologue(true);
    F.bytes({0x8d, 0x46, 16, 0x89, 0x46, 12}); // save &first
    F.alignedLevel(0);
    const auto Setup = F.here();
    const bool Area = Edit == Reserved || Edit == Flags;
    if (Area)
      F.bytes({0x89, 0xe0, 0x8d, 0x4e, 8, 0x89, 0x48, 4, 0x8d, 0x4e, 12, 0x89,
               0x08});
    else
      F.bytes({0x8d, 0x46, 8, 0x8d, 0x4e, 12, 0x50, 0x51});
    const auto Call = F.here();
    const auto Leaf = F.callForward();
    if (!Area)
      F.bytes({0x83, 0xc4, 8});
    if (Edit == Flags)
      F.bytes({0x0f, 0x94, 0xc0}); // sete al
    size_t Scalar = 0;
    if (Edit == AcrossCall || Edit == ReadInCall || Edit == ReadAfterCall) {
      F.bytes({0x8b, 0x4d, 8});
      Scalar = F.callForward();
    }
    if (Edit == ReadAfterCall)
      F.bytes({0x89, 0x56, 20});
    if (Edit == Retry) {
      F.bytes({0xba, 0, 0, 0, 0, 0x85, 0xc0});
      F.bytes({0x75, uint8_t(Setup - F.here() - 2)});
    }
    va_t Handler;
    if (Edit == ReturnDX)
      Handler = F.alignedEpilogue(24);
    else if (Edit == PartialDX)
      Handler = F.alignedEpilogue(24, {}, {0xb2, 0});
    else if (Edit == ReadInHandler)
      Handler = F.alignedEpilogue(24, {0x89, 0x56, 20}, {0xba, 0, 0, 0, 0});
    else
      Handler = F.alignedEpilogue(24, {}, {0xba, 0, 0, 0, 0});
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    if (Scalar) {
      F.landCall(Scalar);
      F.bytes({0x8b, uint8_t(Edit == ReadInCall ? 2 : 1), 0xc3});
    }
    F.landCall(Leaf);
    const bool Spill =
        Area || Edit == Spilled || (Edit >= ShortSpill && Edit <= BadRestore);
    if (Spill)
      F.bytes({0x55, 0x89, 0xe5, 0x50, 0x8b, 0x45, 12, 0x8b, 0x4d, 8});
    else
      F.bytes({0x8b, 0x44, 0x24, 8, 0x8b, 0x4c, 0x24, 4});
    if (Edit == ReadLate)
      F.bytes({0x89, 0x01});
    F.bytes({0x8b, 0x11}); // mov edx,[ecx]
    if (Spill) {
      if (Edit != Uninitialized)
        F.bytes({uint8_t(Edit == ShortSpill ? 0x88 : 0x89), 0x55, 0xfc});
      F.bytes({0x8b, 0x55, uint8_t(Edit == WrongOffset ? 0xfd : 0xfc)});
    }
    if (Edit == SecondRead)
      F.bytes({0x8b, 0x11});
    if (Edit == After)
      F.bytes({0x89, 0x01});
    if (Edit != Unused)
      F.bytes({0xc6, 0x42, uint8_t(Edit == IntoSlot ? 0xfe : 5), 24});
    if (Edit == Escape)
      F.bytes({0x89, 0x10});
    if (Edit != After && Edit != ReadLate && Edit != NoUpdate)
      F.bytes({0x89, 0x01});
    F.bytes({0xc6, 0x40, 1, 51, 0xb8, 3, 0, 0, 0});
    if (Spill)
      F.bytes({0x83, 0xc4, uint8_t(Edit == BadRestore ? 8 : 4), 0x5d});
    F.bytes({0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit <= Reserved);
    if (!View)
      continue;
    for (int At : {-56, -55, -54, -53}) {
      ASSERT_TRUE(View->FrameReads.count(At));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(At), Call));
    }
    // Applying the write at +5 to the replacement at +8 would overlap
    // the pointer itself. The leaf reloaded only the original address.
    for (int At : {-56, -55, -54, -53, -47, -59}) {
      ASSERT_TRUE(View->FrameWrites.count(At));
      EXPECT_TRUE(llvm::is_contained(View->FrameWrites.at(At), Call));
    }
  }
}

TEST(X86SEHDisplay, AProtectedCallKeepsThePositionOfImmediateWords) {
  enum Change {
    Between,
    Prefix,
    SaveDI,
    SaveBX,
    DeadDX,
    ReadSaved,
    BadPop,
    ReadIncoming,
    Partial,
    WrongSlot,
    AddressAsByte,
    ScalarAsAddress,
    StoreScalar,
    Missing,
    HandlerDI,
    HandlerDX,
    ShortCleanup,
    Count
  };
  for (int I = Between; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    // EDX must be independent of the register used to install the chain.
    F.alignedPrologue(/*InstallWithAX=*/true);
    F.bytes({0x8d, 0x46, 8, 0x89, 0x46, 4});
    F.alignedLevel(0);
    F.bytes({0x8d, 0x46, 16, 0x8d, 0x4e, 4, 0x50}); // push &second
    if (Edit == Prefix)
      F.bytes({0x51, 0x6a, 7});
    else {
      if (Edit != Missing)
        F.bytes({0x6a, 7});
      F.bytes({0x51});
    }
    const auto Call = F.here();
    const auto Leaf = F.callForward();
    F.bytes({0x83, 0xc4,
             uint8_t(Edit == ShortCleanup || Edit == Missing ? 8 : 12)});
    F.bytes({0x8b, 0x46, 4, 0xc6, 0x40, 2, 11});
    va_t Handler;
    if (Edit == HandlerDI)
      Handler = F.alignedEpilogue(24, {0x89, 0x7e, 12});
    else if (Edit == HandlerDX)
      Handler = F.alignedEpilogue(24, {0x89, 0x56, 12});
    else if (Edit == DeadDX)
      Handler = F.alignedEpilogue(24, {0xba, 1, 0, 0, 0, 0x89, 0x56, 12});
    else
      Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Leaf);
    const unsigned Reg = Edit == SaveBX                        ? 3
                         : Edit == SaveDI || Edit == HandlerDI ? 7
                                                               : 6;
    F.bytes({uint8_t(0x50 + Reg)});
    if (Edit == ReadIncoming)
      F.bytes({0x89, 0xf0});
    if (Edit == ReadSaved)
      F.bytes({0x8b, 0x04, 0x24});
    if (Edit == Partial)
      F.bytes({0x66});
    F.bytes({0x8b, 0x54, 0x24, uint8_t(Edit == Prefix ? 8 : 12)});
    F.bytes({0x8b, 0x4c, 0x24,
             uint8_t(Edit == Prefix || Edit == WrongSlot ? 12 : 8)});
    F.bytes({0x8b, uint8_t(0x44 + 8 * Reg), 0x24, 16});
    if (Edit == ScalarAsAddress)
      F.bytes({0xc6, 0x02, 9});
    F.bytes({0x88, uint8_t(0x40 + (Edit == AddressAsByte ? 8 : 16) + Reg), 1});
    F.bytes({0x89, uint8_t(1 + 8 * (Edit == StoreScalar ? 2 : Reg))});
    if (Edit == HandlerDX || Edit == DeadDX)
      F.bytes({0x89, 0xf2, 0xc6, 0x42, 2, 9, 0xba, 0, 0, 0, 0});
    if (Edit == HandlerDI)
      F.bytes({0xbf, 0, 0, 0, 0});
    F.bytes(
        {0xb8, 1, 0, 0, 0, uint8_t(Edit == BadPop ? 0x5f : 0x58 + Reg), 0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit <= DeadDX);
    if (!View)
      continue;
    const auto &Writes = View->FrameWrites;
    for (int At : {-64, -63, -62, -61, -51}) {
      ASSERT_TRUE(Writes.count(At));
      EXPECT_TRUE(llvm::is_contained(Writes.at(At), Call));
    }
  }
}

TEST(X86SEHDisplay, ADirectArgumentIsPrivateEvenBeforeTheLeafReturns) {
  enum Change { Dead, KilledDX, SlotDX, ReturnDX, SlotAX };
  for (auto Edit : {Dead, KilledDX, SlotDX, ReturnDX, SlotAX}) {
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue(/*InstallWithAX=*/Edit != SlotAX);
    F.alignedLevel(0);
    F.bytes({0x8d, 0x46, 16, 0x50, 0x6a, 7}); // call leaf(7, &second)
    const auto Call = F.here();
    const auto Leaf = F.callForward();
    F.bytes({0x83, 0xc4, 8});
    va_t Handler;
    if (Edit == SlotAX)
      Handler = F.alignedEpilogue(24, {0xba, 1, 0, 0, 0, 0x89, 0x46, 12});
    else if (Edit == SlotDX)
      Handler = F.alignedEpilogue(24, {0x89, 0x56, 12});
    else if (Edit == KilledDX)
      Handler = F.alignedEpilogue(24, {0xba, 1, 0, 0, 0, 0x89, 0x56, 12});
    else if (Edit == Dead)
      Handler = F.alignedEpilogue(24, {0xba, 1, 0, 0, 0});
    else
      Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Leaf);
    // EAX holds &second before the first load. EDX holds it on the
    // store, then a full overwrite kills it on the ordinary path.
    F.bytes({0x8b, 0x54, 0x24, 8, 0x8b, 0x44, 0x24, 4, 0x88, 0x42, 1});
    F.bytes({0xba, 0, 0, 0, 0, 0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == Dead || Edit == KilledDX);
    if (View) {
      ASSERT_TRUE(View->FrameWrites.count(-51));
      EXPECT_TRUE(llvm::is_contained(View->FrameWrites.at(-51), Call));
    }
  }
}

TEST(X86SEHDisplay, NormalAndHandlerReloadsCanReachOnePointerTest) {
  enum Change {
    Joined,
    HandlerStore,
    NoNormal,
    NoHandler,
    Partial,
    EarlyRead,
    Redefine,
    WrongSlot,
    DifferentRegister,
    Overlap,
    Escape,
    SideExit,
    WrongFlags,
    Count
  };
  for (int I = Joined; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.bytes({0x8d, 0x46, 8, 0x89, 0x46, 4});
    F.alignedLevel(0);
    F.bytes({0x8d, 0x46, 16, 0x8d, 0x4e, 4, 0x50, 0x51});
    const auto Leaf = F.callForward();
    F.bytes({0x83, 0xc4, 8});
    const auto Normal = F.here();
    if (Edit != NoNormal)
      F.bytes({0x8b, 0x4e, 4});
    if (Edit == Partial)
      F.bytes({0xb1, 1});
    if (Edit == EarlyRead)
      F.bytes({0x89, 0x4e, 12});
    if (Edit == Redefine)
      F.bytes({0xb9, 1, 0, 0, 0});
    if (Edit == SideExit) {
      F.bytes({0x85, 0xdb});
      auto Taken = F.jumpForward();
      F.Text[Taken - 1] = 0x74;
      F.bytes({0x90});
      F.landJump(Taken);
    }
    const std::initializer_list<uint8_t> End{
        0x8b,
        0x46,
        16,
        0x89,
        0x46,
        uint8_t(Edit == Overlap ? 5 : 20), // independent local copy
        0x8d,
        0x7e,
        16,
        0x31,
        0xdb,
        0x39,
        0xf9, // cmp ecx,edi
        0x0f,
        uint8_t(Edit == WrongFlags ? 0x92 : 0x94),
        0xc3,
        0x89,
        uint8_t(Edit == Escape ? 0x4e : 0x5e),
        12};
    va_t Handler;
    if (Edit == HandlerStore)
      Handler = F.alignedEpilogue(24, {0x8b, 0x4e, 4, 0xc6, 0x41, 3, 42}, End);
    else if (Edit == NoHandler)
      Handler = F.alignedEpilogue(24, {}, End);
    else
      Handler = F.alignedEpilogue(
          24,
          {0x8b, uint8_t(Edit == DifferentRegister ? 0x46 : 0x4e),
           uint8_t(Edit == WrongSlot ? 20 : 4)},
          End);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Leaf);
    F.bytes({0x8b, 0x44, 0x24, 8, 0x8b, 0x4c, 0x24, 4, 0x89, 0x01});
    F.bytes({0xb8, 1, 0, 0, 0, 0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == Joined || Edit == HandlerStore);
    if (!View)
      continue;
    for (auto Site : {Normal, Handler + 9}) {
      ASSERT_TRUE(View->FrameReads.count(-64));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(-64), Site));
    }
    if (Edit == HandlerStore)
      for (int Target : {-60, -52}) {
        ASSERT_TRUE(View->FrameWrites.count(Target + 3));
        EXPECT_TRUE(
            llvm::is_contained(View->FrameWrites.at(Target + 3), Handler + 12));
      }
  }
}

TEST(X86SEHDisplay, TheParentCanTestWhichPointerTheCallInstalled) {
  enum Change {
    Equal,
    Inverted,
    Reversed,
    First,
    ReplacedDX,
    Subtract,
    SubtractNE,
    Truncate,
    Unrelated,
    WrongSlot,
    Order,
    Difference,
    HighBytes,
    ReadCX,
    ReadOther,
    HandlerOther,
    HighReturn,
    HandlerReturn,
    SaveDifference,
    Count
  };
  for (int I = Equal; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.bytes({0x8d, 0x46, 8, 0x89, 0x46, 4}); // save &first
    F.alignedLevel(0);
    F.bytes({0x8d, 0x46, 16, 0x8d, 0x4e, 4, 0x50, 0x51});
    const auto Body = F.callForward();
    F.bytes({0x83, 0xc4, 8});
    const auto Load = F.here();
    const bool Sub = Edit == Subtract || Edit == SubtractNE ||
                     Edit == Difference || Edit == HighBytes ||
                     Edit == SaveDifference;
    const bool DX =
        Edit == ReplacedDX || Edit == HighReturn || Edit == HandlerReturn;
    const uint8_t Offset = Edit == First ? 8 : Edit == Unrelated ? 12 : 16;
    F.bytes({0x8b, uint8_t(Sub ? 0x46 : 0x4e),
             uint8_t(Edit == WrongSlot ? 12 : 4)});
    F.bytes({0x8d, uint8_t(Sub ? 0x4e : DX ? 0x56 : 0x7e), Offset});
    if (Sub) {
      F.bytes({0x29, 0xc8}); // sub eax,ecx
      if (Edit == SaveDifference)
        F.bytes({0x89, 0x46, 20});
      if (Edit != Difference)
        F.bytes({0x0f, uint8_t(Edit == SubtractNE ? 0x95 : 0x94), 0xc0});
      if (Edit != HighBytes)
        F.bytes({0x0f, 0xb6, 0xc0});
    } else {
      F.bytes({0x31, 0xc0}); // xor eax,eax
      if (Edit == Truncate)
        F.bytes({0x66});
      F.bytes({0x39, uint8_t(Edit == Reversed ? 0xcf : DX ? 0xd1 : 0xf9)});
      F.bytes({0x0f,
               uint8_t(Edit == Inverted ? 0x95
                       : Edit == Order  ? 0x92
                                        : 0x94),
               0xc0});
      if (Edit == ReplacedDX || Edit == HandlerReturn)
        F.bytes({0xba, 1, 0, 0, 0});
      if (Edit == ReadCX || Edit == ReadOther)
        F.bytes({0x89, uint8_t(Edit == ReadCX ? 0x4e : 0x7e), 20});
    }
    F.bytes({0x89, 0x46, 12}); // store the scalar result
    va_t Handler;
    if (Edit == HandlerOther)
      Handler = F.alignedEpilogue(24, {0x89, 0x7e, 20});
    else if (Edit == ReplacedDX || Edit == HighReturn)
      Handler = F.alignedEpilogue(24, {0xba, 0, 0, 0, 0});
    else
      Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Body);
    F.bytes({0x8b, 0x44, 0x24, 8, 0x8b, 0x4c, 0x24, 4, 0x89, 0x01});
    F.bytes({0xb8, 1, 0, 0, 0, 0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == Equal || Edit == Inverted ||
                                    Edit == Reversed || Edit == First ||
                                    Edit == ReplacedDX || Edit == Subtract ||
                                    Edit == SubtractNE);
    if (!View)
      continue;
    for (int Offset = -64; Offset != -60; ++Offset) {
      ASSERT_TRUE(View->FrameReads.count(Offset));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(Offset), Load));
    }
    for (const auto &[Offset, Reads] : View->FrameReads)
      if (Offset < -64 || Offset >= -60)
        EXPECT_FALSE(llvm::is_contained(Reads, Load));
  }
}

TEST(X86SEHDisplay, AParentComparisonCanReadTheWordInMemory) {
  enum Change {
    Memory,
    Reversed,
    Inverted,
    LowOnly,
    HighByte,
    ClearsDX,
    ReturnsDX,
    WriteBack,
    Subtract,
    WrongByte,
    WideRead,
    WrongResult,
    Truncate,
    AdjacentWord,
    Interior,
    SlotAddress,
    Clobber,
    Order,
    Escape,
    HandlerReads,
    Count
  };
  for (int I = Memory; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.bytes({0x8d, 0x46, 8, 0x89, 0x46, 4}); // save &local
    F.alignedLevel(0);
    F.bytes({0xb8, 1, 0, 0, 0});
    const auto Body = F.callForward();

    const bool Sub = Edit == Subtract || Edit == WrongByte ||
                     Edit == WideRead || Edit == WrongResult;
    va_t Read = F.here();
    if (Sub)
      F.bytes({0x8b, 0x4e, 4}); // mov ecx,[esi+4]
    const uint8_t Offset = Edit == Interior ? 9 : Edit == SlotAddress ? 4 : 8;
    const bool CL = Edit == LowOnly || Edit == HighByte;
    const bool DL = Edit == ClearsDX || Edit == ReturnsDX;
    F.bytes({0x8d, uint8_t(CL ? 0x4e : DL ? 0x56 : 0x7e), Offset});
    if (CL || DL) {
      // SETE writes the low byte of the register holding the address.
      Read = F.here();
      F.bytes({0x39, uint8_t(CL ? 0x4e : 0x56), 4});
      F.bytes({0x0f, 0x94, uint8_t(CL ? 0xc1 : 0xc2)});
      if (CL) {
        F.bytes({0x74, 3}); // one path skips the first read
        F.bytes({0x0f, 0xb6, uint8_t(Edit == HighByte ? 0xc5 : 0xc1)});
        F.bytes({0x0f, 0xb6, 0xc1}); // movzx eax,cl
      } else {
        F.bytes({0x88, 0x56, 20}); // store DL
        if (Edit == ClearsDX)
          F.bytes({0xba, 1, 0, 0, 0});
      }
    } else if (Sub) {
      F.bytes({0x29, 0xf9}); // sub ecx,edi
      F.bytes({0x0f, 0x94, uint8_t(Edit == WrongByte ? 0xc0 : 0xc1)});
      F.bytes({0x0f, uint8_t(Edit == WideRead ? 0xb7 : 0xb6),
               uint8_t(Edit == WrongResult ? 0xc1 : 0xc9)});
      F.bytes({0x89, 0x4e, 20}); // store ECX
    } else {
      F.bytes({0x31, uint8_t(Edit == Clobber ? 0xff : 0xd2)});
      Read = F.here();
      if (Edit == Truncate)
        F.bytes({0x66});
      F.bytes({uint8_t(Edit == Reversed    ? 0x3b
                       : Edit == WriteBack ? 0x29
                                           : 0x39),
               0x7e, uint8_t(Edit == AdjacentWord ? 12 : 4)});
      F.bytes({0x0f,
               uint8_t(Edit == Inverted ? 0x95
                       : Edit == Order  ? 0x92
                                        : 0x94),
               0xc2});
      F.bytes({0x89, uint8_t(Edit == Escape ? 0x7e : 0x56), 20});
    }
    va_t Handler;
    if (Edit == HandlerReads)
      Handler = F.alignedEpilogue(24, {0x89, 0x7e, 20});
    else if (DL)
      Handler = F.alignedEpilogue(24, {0xba, 0, 0, 0, 0});
    else
      Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Body);
    F.bytes({0xb8, 1, 0, 0, 0, 0xc3});
    F.scope(-1, Filter, Handler);

    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == Memory || Edit == Reversed ||
                                    Edit == Inverted || Edit == Subtract ||
                                    Edit == LowOnly || Edit == ClearsDX);
    if (!View)
      continue;
    for (int Offset = -64; Offset != -60; ++Offset) {
      ASSERT_TRUE(View->FrameReads.count(Offset));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(Offset), Read));
    }
    for (const auto &[Offset, Writes] : View->FrameWrites)
      EXPECT_FALSE(llvm::is_contained(Writes, Read));
  }
}

TEST(X86SEHDisplay, AFilterFollowsAWordHeldByItsInstaller) {
  enum Change {
    Write,
    Read,
    Replaced,
    CrossReplacement,
    Ignored,
    OtherWord,
    Half,
    Unaligned,
    IntoSlot,
    CrossParent,
    ReturnPointer,
    CopyPointer,
    Truncate,
    SaveAddress,
    OverwriteSlot,
    Count
  };
  for (int I = Write; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.bytes({0x8d, 0x46, 8, 0x89, 0x46, 4}); // [esi+4] = &local
    F.alignedLevel(0);
    const bool Changes = Edit == Replaced || Edit == CrossReplacement;
    if (Changes) {
      F.bytes({0x8d, 0x46, uint8_t(Edit == Replaced ? 16 : 21)});
      F.bytes({0x8d, 0x4e, 4, 0x50, 0x51}); // pass &slot and the next address
    } else
      F.bytes({0xb8, 1, 0, 0, 0});
    const auto Body = F.callForward();
    if (Changes)
      F.bytes({0x83, 0xc4, 8});
    const auto Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    const int Slot = Edit == OtherWord ? 12 : Edit == Unaligned ? 5 : 4;
    F.bytes({0x55, 0x89, 0xe5, 0x8b, 0x4d, 0});
    F.bytes({0x8d, 0x41, uint8_t(Slot - 52), 0x50});
    const auto Call = F.here();
    const auto Leaf = F.callForward();
    F.bytes({0x83, 0xc4, 4, 0x5d, 0xc3});
    F.landCall(Body);
    if (Changes)
      F.bytes({0x8b, 0x44, 0x24, 8, 0x8b, 0x4c, 0x24, 4, 0x89, 0x01});
    F.bytes({0xb8, 1, 0, 0, 0, 0xc3});
    F.landCall(Leaf);
    F.bytes({0x8b, 0x44, 0x24, 4}); // mov eax,[esp+4]
    if (Edit == OverwriteSlot)
      F.bytes({0xc6, 0x00, 0});
    if (Edit == Half)
      F.bytes({0x66});
    F.bytes({0x8b, 0x00}); // mov eax,[eax]
    if (Edit == Truncate)
      F.bytes({0xb0, 0});
    if (Edit == CopyPointer)
      F.bytes({0x89, 0xc1}); // mov ecx,eax
    if (Edit == SaveAddress)
      F.bytes({0x89, 0x40, 4}); // mov [eax+4],eax
    if (Edit == Read)
      F.bytes({0x8b, 0x40, 4}); // mov eax,[eax+4]
    else {
      const int At = Edit == IntoSlot ? -1 : Edit == CrossParent ? 16 : 3;
      if (Edit != Ignored)
        F.bytes({0xc6, 0x40, uint8_t(At), 42});
      if (Edit != ReturnPointer)
        F.bytes({0xb8, 1, 0, 0, 0});
    }
    F.bytes({0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(),
              Edit == Write || Edit == Read || Edit == Replaced);
    if (!View)
      continue;
    for (int Offset = -64; Offset != -60; ++Offset) {
      ASSERT_TRUE(View->FrameReads.count(Offset));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(Offset), Call));
    }
    const auto &Refs = Edit == Read ? View->FrameReads : View->FrameWrites;
    const int Begin = Edit == Read ? -56 : -57;
    const int Limit = Edit == Read ? -52 : -56;
    for (int Offset = Begin; Offset != Limit; ++Offset) {
      ASSERT_TRUE(Refs.count(Offset));
      EXPECT_TRUE(llvm::is_contained(Refs.at(Offset), Call));
    }
    if (Edit == Replaced) {
      ASSERT_TRUE(Refs.count(-49));
      EXPECT_TRUE(llvm::is_contained(Refs.at(-49), Call));
    }
  }
}

TEST(X86SEHDisplay, AFilterCanTestTheIdentityOfAPrivatePointer) {
  enum Change {
    Equal,
    NotEqual,
    Reversed,
    Subtract,
    Truncated,
    Offset,
    Order,
    Sign,
    Parity,
    Arithmetic,
    Difference,
    HighBytes,
    Escapes,
    CallerCX,
    HandlerCX,
    NoSlot,
    Unrelated,
    StoredDifference,
    Count
  };
  for (int I = Equal; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.bytes({0x8d, 0x46, 8, 0x89, 0x46, 4}); // save &local
    F.alignedLevel(0);
    F.bytes({0xb8, 1, 0, 0, 0});
    const auto Body = F.callForward();
    const auto Handler = Edit == HandlerCX
                             ? F.alignedEpilogue(24, {0x89, 0x4e, 12})
                             : F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0x8b, 0x4d, 0});
    F.bytes({0x8d, 0x41, uint8_t((Edit == NoSlot ? 12 : 4) - 52)});
    F.bytes({0x8d, 0x51, uint8_t((Edit == Unrelated ? 12 : 8) - 52)});
    F.bytes({0x52, 0x50});
    const auto Call = F.here();
    const auto Leaf = F.callForward();
    F.bytes({0x83, 0xc4, 8});
    if (Edit == CallerCX)
      F.bytes({0x89, 0xc8}); // mov eax,ecx
    F.bytes({0x5d, 0xc3});
    F.landCall(Body);
    F.bytes({0xb8, 1, 0, 0, 0, 0xc3});
    F.landCall(Leaf);
    F.bytes(
        {0x8b, 0x44, 0x24, 4, 0x8b, 0x00}); // mov eax,[esp+4]; mov eax,[eax]
    F.bytes({0x8b, 0x4c, 0x24, 8});         // mov ecx,[esp+8]
    if (Edit == Offset)
      F.bytes({0x8d, 0x40, 4});
    if (Edit == Truncated)
      F.bytes({0x66});
    if (Edit == Arithmetic)
      F.bytes({0x01, 0xc8}); // add eax,ecx
    else if (Edit == Subtract || Edit == Difference || Edit == HighBytes ||
             Edit == StoredDifference)
      F.bytes({0x29, 0xc8}); // sub eax,ecx
    else
      F.bytes({0x39, uint8_t(Edit == Reversed ? 0xc1 : 0xc8)});
    if (Edit == StoredDifference)
      F.bytes({0x89, 0x01}); // mov [ecx],eax
    if (Edit == Escapes) {
      F.bytes({0x89, 0xc2, 0xb8, 1, 0, 0, 0}); // retain the pointer in EDX
    } else if (Edit != Difference) {
      const uint8_t Set = Edit == Order      ? 0x92
                          : Edit == Sign     ? 0x98
                          : Edit == Parity   ? 0x9a
                          : Edit == NotEqual ? 0x95
                                             : 0x94;
      // Write AL over the subtraction result, or use a fresh DL.
      const bool InAX = Edit == Subtract || Edit == HighBytes;
      if (!InAX)
        F.bytes({0xba, 0, 0, 0, 0});
      F.bytes({0x0f, Set, uint8_t(InAX ? 0xc0 : 0xc2)});
      if (Edit != HighBytes)
        F.bytes({0x0f, 0xb6, uint8_t(InAX ? 0xc0 : 0xc2)});
    }
    F.bytes({0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == Equal || Edit == NotEqual ||
                                    Edit == Reversed || Edit == Subtract);
    if (!View)
      continue;
    for (int Offset = -64; Offset != -60; ++Offset) {
      ASSERT_TRUE(View->FrameReads.count(Offset));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(Offset), Call));
    }
    for (const auto &Entry : View->FrameWrites)
      EXPECT_FALSE(llvm::is_contained(Entry.second, Call));
  }
}

TEST(X86SEHDisplay, AFilterCanWriteThroughThePointerItCompared) {
  enum Change {
    Reload,
    Reuse,
    ReloadTwice,
    UnusedMiddle,
    SaveBX,
    SaveDI,
    BadRestore,
    ReadSaved,
    Incoming,
    Address,
    UnusedReload,
    PartialReload,
    WrongArgument,
    RepeatedArgument,
    CrossTarget,
    WriteSlot,
    CopyPointer,
    Order,
    CallerDX,
    HandlerDX,
    ReturnDX,
    ReturnHighBytes,
    Count
  };
  for (int I = Reload; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.bytes({0x8d, 0x46, 8, 0x89, 0x46, 4}); // save &first
    F.alignedLevel(0);
    F.bytes({0x8d, 0x46, 16, 0x8d, 0x4e, 4, 0x50, 0x51});
    const auto Body = F.callForward();
    F.bytes({0x83, 0xc4, 8});
    va_t Handler;
    if (Edit == HandlerDX)
      Handler = F.alignedEpilogue(24, {0x89, 0x56, 20, 0xba, 0, 0, 0, 0});
    else if (Edit == ReturnDX)
      Handler = F.alignedEpilogue(24);
    else if (Edit == ReturnHighBytes)
      Handler = F.alignedEpilogue(24, {0x66, 0xba, 0, 0});
    else
      Handler = F.alignedEpilogue(24, {0xba, 0, 0, 0, 0}); // clear EDX

    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0x8b, 0x4d, 0});
    const int First = Edit == WrongArgument      ? 12
                      : Edit == RepeatedArgument ? 16
                                                 : 8;
    F.bytes({0x8d, 0x41, uint8_t(4 - 52), 0x8d, 0x51, uint8_t(First - 52)});
    F.bytes({0x8d, 0x49, uint8_t(16 - 52), 0x51, 0x52, 0x50});
    const auto Call = F.here();
    const auto Leaf = F.callForward();
    F.bytes({0x83, 0xc4, 12});
    if (Edit == CallerDX)
      F.bytes({0x89, 0xd0});
    F.bytes({0x5d, 0xc3});
    F.landCall(Body);
    F.bytes({0x8b, 0x44, 0x24, 8, 0x8b, 0x4c, 0x24, 4, 0x89, 0x01});
    F.bytes({0xb8, 1, 0, 0, 0, 0xc3});

    F.landCall(Leaf);
    const unsigned Reg = Edit == SaveBX ? 3 : Edit == SaveDI ? 7 : 6;
    F.bytes({uint8_t(0x50 + Reg)});
    if (Edit == ReadSaved)
      F.bytes({0x8b, 0x04, 0x24});
    if (Edit == Incoming)
      F.bytes({0x89, 0xf0}); // mov eax,esi
    F.bytes({0x8b, 0x44, 0x24, 12, 0x8b, 0x4c, 0x24, 8});
    F.bytes({0x8b, 0x11, 0x0f, 0xb6, 0x40, 5}); // EDX = *slot, EAX = first[5]
    if (Edit == Address)
      F.bytes({0x89, 0xce}); // mov esi,ecx
    else
      F.bytes({0x8d, uint8_t(0x40 + 8 * Reg), 100}); // lea reg,[eax+100]
    F.bytes({0x3b, 0x54, 0x24, 16});                 // cmp edx,[esp+16]
    F.bytes(
        {0x0f, uint8_t(Edit == Order ? 0x42 : 0x45), uint8_t(0xc0 + 8 * Reg)});
    if (Edit == WriteSlot)
      F.bytes({0x89, 0x01});
    if (Edit != Reuse) {
      if (Edit == PartialReload)
        F.bytes({0x66});
      F.bytes({0x8b, 0x01}); // mov eax,[ecx]
    }
    if (Edit == ReloadTwice)
      F.bytes({0x0f, 0xb6, 0x40, 3}); // read the first reload's target
    if (Edit == ReloadTwice || Edit == UnusedMiddle)
      F.bytes({0x8b, 0x01});
    const bool Old = Edit == Reuse || Edit == UnusedReload;
    F.bytes({0xc6, uint8_t(Old ? 0x42 : 0x40),
             uint8_t(Edit == CrossTarget ? 8 : 2), 0xa5});
    if (Edit == CopyPointer)
      F.bytes({0x89, 0xc2}); // replace EDX with another copy
    F.bytes({0xb8, 1, 0, 0, 0, uint8_t(Edit == BadRestore ? 0x5f : 0x58 + Reg),
             0xc3});

    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == Reload || Edit == Reuse ||
                                    Edit == ReloadTwice || Edit == SaveBX ||
                                    Edit == SaveDI);
    if (!View)
      continue;
    for (const int Offset : {-64, -63, -62, -61, -55}) {
      ASSERT_TRUE(View->FrameReads.count(Offset));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(Offset), Call));
    }
    if (Edit == ReloadTwice) {
      for (const int Offset : {-57, -49}) {
        ASSERT_TRUE(View->FrameReads.count(Offset));
        EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(Offset), Call));
      }
    }
    for (const int Offset : {-58, -50}) {
      ASSERT_TRUE(View->FrameWrites.count(Offset));
      EXPECT_TRUE(llvm::is_contained(View->FrameWrites.at(Offset), Call));
    }
  }
}

static void addRecordWord(BinaryImage &Image, va_t Data, bool Backed) {
  Segment Bytes;
  Bytes.Name = ".data";
  Bytes.VA = Data;
  Bytes.Size = sizeof(uint32_t);
  if (Backed)
    Bytes.Data.resize(Bytes.Size);
  Bytes.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Section Storage;
  Storage.Name = Bytes.Name;
  Storage.VA = Bytes.VA;
  Storage.Flags = Bytes.Flags;
  Storage.Size = Bytes.Size;
  Image.Segments.push_back(std::move(Bytes));
  Image.Sections.push_back(std::move(Storage));
}

TEST(X86SEHDisplay, AnOuterPrintUsesOnlyCheckedIntegerWords) {
  enum Change {
    Push,
    Reserved,
    MissingWord,
    SpareWord,
    WrongCleanup,
    Pointer,
    Float,
    Dynamic,
    Writable,
    WrongProvider,
    Delayed,
    DelayedAlias,
    DelayedFirst,
    MissingSlot,
    WrongThunk,
    WrongImport,
    PrivateBase,
    CopyBase,
    Undefined,
    LowByteOnly,
    Gap,
    InsideTry,
    CleanupFlags,
    CallFlags,
    ReadScratch,
    ReadArea,
    RelocatedText,
    MissingEnd,
    EmptyFormat,
    Lengths,
    Count
  };
  constexpr va_t Data = 0x403000;
  for (int I = Push; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue(true);
    F.alignedLevel(0);
    F.bytes({0xc7, 0x46, 16, 42, 0, 0, 0}); // mov dword ptr [esi+16],42
    if (Edit == LowByteOnly)
      F.bytes({0xb2, 42}); // mov dl,42
    else if (Edit == CopyBase)
      F.bytes({0x89, 0xf2}); // mov edx,esi
    else if (Edit != Undefined)
      F.bytes({0x8b, 0x56, 16}); // mov edx,[esi+16]
    if (Edit != InsideTry)
      F.alignedLevel(-1);

    const bool Area = Edit == Reserved || Edit == Gap || Edit == CallFlags ||
                      Edit == ReadArea;
    const auto Read = F.here();
    if (Area)
      F.bytes({0x89, 0xe0, 0x89, 0x50, uint8_t(Edit == Gap ? 8 : 4), 0xc7,
               0x00}); // mov eax,esp; mov [eax+4],edx; mov [eax],format
    else {
      if (Edit != MissingWord)
        F.bytes({0xff, 0x76, 16}); // push dword ptr [esi+16]
      F.bytes({uint8_t(Edit == PrivateBase ? 0x56 : 0x52), 0x68});
    }
    emit32(F.Text, kRData + 16);
    const auto Call = F.here();
    const auto Thunk = F.callForward();
    if (!Area)
      F.bytes({0x83, 0xc4,
               uint8_t(Edit == WrongCleanup || Edit == MissingWord ? 8 : 12)});
    if (Edit == CallFlags || Edit == CleanupFlags)
      F.bytes({0x0f, 0x94, 0xc1}); // sete cl
    if (Edit == ReadScratch)
      F.bytes({0x89, 0x56, 8}); // mov [esi+8],edx
    if (Edit == ReadArea)
      F.bytes({0x8b, 0x56, 4}); // mov edx,[esi+4]
    const auto Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Thunk);
    const auto Site = F.here();
    F.bytes({0xff, 0x25}); // jmp dword ptr [Data]
    emit32(F.Text, Edit == WrongThunk ? Data + 4 : Data);
    F.scope(-1, Filter, Handler);
    F.RData.resize(16);
    std::string Format = Area || Edit == SpareWord ? "%u" : "%% %016llx";
    if (Edit == Pointer)
      Format = "%u%n";
    if (Edit == Float)
      Format = "%f";
    if (Edit == Dynamic)
      Format = "%*u";
    if (Edit == EmptyFormat)
      Format.clear();
    if (Edit == Lengths)
      Format = "%hu %ld";
    F.RData.insert(F.RData.end(), Format.begin(), Format.end());
    auto Image = F.build();
    if (Edit == RelocatedText)
      Image.DataPtrRelocSlots.insert(kRData + 20);
    if (Edit == MissingEnd)
      Image.Segments.back().Data.resize(16 + Format.size());
    if (Edit == Writable) {
      Image.Segments.back().Flags =
          SegmentFlags::Readable | SegmentFlags::Writable;
      Image.Sections.back().Flags = Image.Segments.back().Flags;
    }
    addRecordWord(Image, Data, Edit != MissingSlot);
    Image.Sections.back().FileSz = Image.Segments.back().FileSz =
        Image.Segments.back().Data.size();
    auto &Callee = Image.Imports.emplace_back();
    Callee.IATAddr = Data;
    Callee.Name = Edit == WrongImport ? "scanf" : "printf";
    Callee.Module = Edit == WrongProvider ? "other.dll" : "msvcrt.dll";
    Callee.IsDelayImport = Edit == Delayed;
    if (Edit != MissingSlot)
      ASSERT_TRUE(Image.recordImportStorageSlot(
          Data, Callee.Name, 0, ImportStorageEvidence::ImportDirectory));
    if (Edit == DelayedAlias || Edit == DelayedFirst) {
      Image.Imports.push_back(Callee);
      Image.Imports[Edit == DelayedFirst ? 0 : 1].IsDelayImport = true;
    }
    Image.ImportStubIndices[Site] = Edit == DelayedFirst ? 1 : 0;
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(),
              Edit == Push || Edit == Reserved || Edit == Lengths);
    if (!View)
      continue;
    ASSERT_EQ(View->PrivateStackCalls.size(), 1u);
    const auto &[Key, Out] = *View->PrivateStackCalls.begin();
    EXPECT_EQ(Key.first, Call);
    EXPECT_EQ(Out.Target, Site);
    ASSERT_EQ(Out.Stores.size(), Area ? 2u : 3u);
    EXPECT_EQ(Out.Stores.front().first, Call - (Area ? 6 : 5));
    if (!Area) {
      EXPECT_EQ(Out.Stores.back().first, Read);
      ASSERT_TRUE(View->FrameReads.count(-52));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(-52), Read));
    }
  }
}

TEST(X86SEHDisplay, AParentCanReadAScalarFromImageStorage) {
  enum Change {
    Read,
    ModRM,
    LastByte,
    ReadOnly,
    CrossEnd,
    Missing,
    Unmapped,
    Executable,
    UnreadableSection,
    UnreadableSegment,
    Duplicate,
    PartialImport,
    ViaRegister,
    ThroughWord,
    Segmented,
    Count
  };
  constexpr va_t Data = kRData + 0x1000;
  for (int I = Read; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.alignedLevel(0);
    const auto Body = F.callForward();
    va_t At = Data;
    if (Edit == LastByte)
      At += sizeof(uint32_t) - 1;
    if (Edit == CrossEnd)
      ++At;
    if (Edit == Unmapped)
      At += sizeof(uint32_t);
    if (Edit == Executable)
      At = kText;
    const auto Load = F.here();
    if (Edit == Segmented)
      F.bytes({0x65});
    if (Edit == Read)
      F.bytes({0xa1}); // mov eax,[address]
    else if (Edit == LastByte || Edit == PartialImport)
      F.bytes({0x0f, 0xb6, 0x05}); // movzx eax,byte ptr [address]
    else if (Edit == ViaRegister)
      F.bytes({0xb8});
    else
      F.bytes({0x8b, 0x15}); // mov edx,[address]
    emit32(F.Text, At);
    if (Edit == ViaRegister)
      F.bytes({0x8b, 0x10}); // mov edx,[eax]
    if (Edit == ThroughWord)
      F.bytes({0x8b, 0x02}); // mov eax,[edx]
    const auto Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Body);
    F.bytes({0xb8, 1, 0, 0, 0, 0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    addRecordWord(Image, Data, Edit != Missing);
    if (Edit == ReadOnly) {
      Image.Sections.back().Flags = SegmentFlags::Readable;
      Image.Segments.back().Flags = SegmentFlags::Readable;
    }
    if (Edit == UnreadableSection)
      Image.Sections.back().Flags = SegmentFlags::Writable;
    if (Edit == UnreadableSegment)
      Image.Segments.back().Flags = SegmentFlags::Writable;
    if (Edit == Duplicate)
      Image.Sections.push_back(Image.Sections.back());
    if (Edit == PartialImport)
      Image.Imports.emplace_back().IATAddr = Data;
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(), Edit == Read || Edit == ModRM ||
                                    Edit == LastByte || Edit == ReadOnly);
    if (View)
      for (const auto &Entry : View->FrameReads)
        EXPECT_FALSE(llvm::is_contained(Entry.second, Load));
  }
}

TEST(X86SEHDisplay, ALeafMayRecordTheByteButNotItsAddress) {
  enum Change {
    Record,
    ModRM,
    ClearFirst,
    ReadOnly,
    Overrun,
    MissingBytes,
    Ambiguous,
    ImportSlot,
    Pointer,
    Truncated,
    StaleReturn,
    StaleECX,
    ViaRegister,
    ClearReadOnly,
    Count
  };
  constexpr va_t Data = kRData + 0x1000;
  for (int I = Record; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    if (Edit == ClearFirst || Edit == ClearReadOnly) {
      F.bytes({0xc7, 0x05}); // mov dword ptr [address],0
      emit32(F.Text, Edit == ClearFirst ? Data : kRData);
      emit32(F.Text, 0);
    }
    F.alignedLevel(0);
    F.bytes({0x8d, 0x46, 8, 0x50}); // lea eax,[esi+8]; push eax
    const auto Call = F.here();
    auto Leaf = F.callForward();
    F.bytes({0x83, 0xc4, 4});
    const auto Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Leaf);
    if (Edit == StaleECX) {
      F.bytes({0x8b, 0x4c, 0x24, 4}); // mov ecx,[esp+4]
      F.bytes({0x8a, 0x49, 6});       // mov cl,[ecx+6]
      F.bytes({0x0f, 0xb6, 0xc1});    // movzx eax,cl
    } else {
      F.bytes({0x8b, 0x44, 0x24, 4}); // mov eax,[esp+4]
      if (Edit == Pointer)
        F.bytes({0x8a, 0x48, 6}); // mov cl,[eax+6]
      else {
        F.bytes({0x8a, 0x40, 6}); // mov al,[eax+6]
        if (Edit != Truncated && Edit != StaleReturn)
          F.bytes({0x0f, 0xb6, 0xc0}); // movzx eax,al
      }
    }
    if (Edit == ViaRegister)
      F.bytes({0x89, 0x01}); // mov [ecx],eax
    else {
      if (Edit == ModRM)
        F.bytes({0x89, 0x05}); // mov [address],eax
      else if (Edit == StaleReturn)
        F.bytes({0xa2}); // mov [address],al
      else
        F.bytes({0xa3}); // mov [address],eax
      emit32(F.Text, Edit == ReadOnly ? kRData : Data + (Edit == Overrun));
    }
    if (Edit != StaleReturn)
      F.bytes({0xb8, 1, 0, 0, 0});
    F.bytes({0xc3});
    F.scope(-1, Filter, Handler);
    auto Image = F.build();
    addRecordWord(Image, Data, Edit != MissingBytes);
    if (Edit == Ambiguous)
      Image.Sections.push_back(Image.Sections.back());
    if (Edit == ImportSlot)
      Image.Imports.emplace_back().IATAddr = Data;
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(Image, Dec, kText);
    ASSERT_TRUE(Low.RegistrationStates);
    const auto &View = Low.RegistrationStates->Display;
    EXPECT_EQ(View.has_value(),
              Edit == Record || Edit == ModRM || Edit == ClearFirst);
    if (View) {
      ASSERT_TRUE(View->FrameReads.count(-54));
      EXPECT_TRUE(llvm::is_contained(View->FrameReads.at(-54), Call));
    }
  }
}

TEST(X86SEHDisplay, AProtectedCallKeepsTheOrderOfBorrowedWords) {
  enum Change {
    Push,
    Reserve,
    Reverse,
    StoreLowFirst,
    Same,
    FromBase,
    AliasUpper,
    RepeatSlot,
    ReadSlot,
    ReloadCX,
    Partial,
    Missing,
    Gap,
    ShortCleanup,
    TooFar,
    ThirdWord,
    LateFlags,
    Count
  };
  for (int I = Push; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.alignedLevel(0);
    const bool Reserved = Edit == Reserve || Edit == StoreLowFirst ||
                          Edit == AliasUpper || Edit == ReadSlot ||
                          Edit == Partial || Edit == Missing || Edit == Gap ||
                          Edit == RepeatSlot;
    const uint8_t Second = Edit == Same ? 8 : Edit == AliasUpper ? 4 : 16;
    const uint8_t First = Edit == FromBase ? 0 : 8;
    if (Reserved) {
      F.bytes({0x89, 0xe0}); // mov eax,esp
      const auto Put = [&](uint8_t At, uint8_t Target, bool Byte) {
        F.bytes({0x8d, 0x4e, Target}); // lea ecx,[esi+Target]
        F.bytes({uint8_t(Byte ? 0x88 : 0x89), 0x48, At});
      };
      if (Edit == StoreLowFirst)
        Put(0, First, false);
      Put(Edit == Gap ? 8 : 4, Second, Edit == Partial);
      if (Edit == RepeatSlot)
        Put(4, First, false);
      if (Edit != StoreLowFirst && Edit != Missing)
        Put(0, First, false);
    } else {
      F.bytes({0x8d, 0x46, Second}); // lea eax,[esi+Second]
      if (Edit == FromBase)
        F.bytes({0x89, 0xf1}); // mov ecx,esi
      else
        F.bytes({0x8d, 0x4e, First});
      if (Edit == Reverse)
        F.bytes({0x51, 0x50}); // push ecx; push eax
      else
        F.bytes({0x50, 0x51});
    }
    const auto Call = F.here();
    auto Leaf = F.callForward();
    if (!Reserved)
      F.bytes({0x83, 0xc4, uint8_t(Edit == ShortCleanup ? 4 : 8)});
    if (Edit == ReadSlot)
      F.bytes({0x0f, 0xb6, 0x56, 7}); // movzx edx,byte [esi+7]
    if (Edit == ReloadCX)
      F.bytes({0x89, 0x4e, 16}); // mov [esi+16],ecx
    if (Edit == LateFlags)
      F.bytes({0x0f, 0x94, 0xc2}); // sete dl
    const auto Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    F.bytes({0x55, 0x89, 0xe5, 0xb8, 1, 0, 0, 0, 0x5d, 0xc3});
    F.landCall(Leaf);
    copyParentByte(F, Edit == ThirdWord ? 12 : 8, Edit == TooFar ? 8 : 4);
    F.scope(-1, Filter, Handler);
    expectBorrowedWords(F.build(), Call, Edit < AliasUpper,
                        Edit == Reverse ? Second : First,
                        Edit == Reverse ? First : Second);
  }
}

TEST(X86SEHDisplay, AFilterKeepsTheOrderOfBorrowedWords) {
  enum Change {
    Push,
    Reserve,
    Same,
    Reverse,
    ShortCleanup,
    ReloadAfter,
    ReloadBelow,
    ThirdWord,
    Guard,
    CrossesGuard,
    Half,
    Mixed,
    Gap,
    Duplicate,
    Reload,
    Count
  };
  for (int I = Push; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(Edit);
    Frame F;
    F.alignedPrologue();
    F.alignedLevel(0);
    const auto Handler = F.alignedEpilogue(24);
    const auto Filter = F.here();
    // Get the parent EBP, then the addresses of two private words.
    const int Source = Edit == Same ? 8 : Edit == Guard ? 24 : 16;
    F.bytes({0x55, 0x89, 0xe5, 0x8b, 0x4d, 0});
    F.bytes({0x8d, 0x41, uint8_t(8 - 52), 0x8d, 0x51, uint8_t(Source - 52)});
    if (Edit == Reserve || Edit == Half || Edit == Duplicate || Edit == Gap) {
      F.bytes({0x83, 0xec, uint8_t(Edit == Gap ? 12 : 8)});
      F.bytes({0x89, 0x04, 0x24}); // mov [esp],eax
      if (Edit == Duplicate)
        F.bytes({0x89, 0x14, 0x24}); // mov [esp],edx
      F.bytes({uint8_t(Edit == Half ? 0x88 : 0x89), 0x54, 0x24,
               uint8_t(Edit == Gap ? 8 : 4)}); // mov [esp+4],edx
    } else if (Edit == Reverse)
      F.bytes({0x50, 0x52}); // push eax; push edx
    else {
      F.bytes({0x52}); // push edx
      if (Edit == Reload)
        F.bytes({0x8b, 0x0c, 0x24}); // mov ecx,[esp]
      if (Edit == Mixed)
        F.bytes({0x6a, 0}); // push 0
      else
        F.bytes({0x50}); // push eax
    }
    const auto Call = F.here();
    auto Leaf = F.callForward();
    if (Edit == ReloadAfter)
      F.bytes({0x8b, 0x14, 0x24}); // mov edx,[esp]
    const auto Cleanup = Edit == Gap ? 12 : Edit == ShortCleanup ? 4 : 8;
    F.bytes({0x83, 0xc4, uint8_t(Cleanup)});
    if (Edit == ReloadBelow)
      F.bytes({0x8b, 0x54, 0x24, 0xf8}); // mov edx,[esp-8]
    F.bytes({0x5d, 0xc3});
    F.landCall(Leaf);
    copyParentByte(F, Edit == ThirdWord ? 12 : 8, Edit == CrossesGuard ? 8 : 4);
    F.scope(-1, Filter, Handler);
    expectBorrowedWords(F.build(), Call, Edit <= Reverse,
                        Edit == Reverse ? Source : 8,
                        Edit == Reverse ? 8 : Source);
  }
}

TEST(X86SEHDisplay, AFilterWritesPartOfTheWordItsHandlerReads) {
  for (uint8_t At : {9, 10, 11}) {
    SCOPED_TRACE(At);
    const std::string Text = decompileGuarded(makeExcept([&](Frame &F) {
      // mov byte ptr [ebp + At], 42; mov eax, 1; ret
      F.bytes({0xc6, 0x45, At, 42, 0xb8, 1, 0, 0, 0, 0xc3});
    }));
    const size_t AtFilter = Text.find("__except (");
    ASSERT_NE(AtFilter, std::string::npos) << Text;
    const auto Filter =
        Text.substr(AtFilter, Text.find('\n', AtFilter) - AtFilter);
    EXPECT_TRUE(has(Filter, " = 0x2A") || has(Filter, " = 42")) << Text;
    EXPECT_TRUE(has(Filter, ", EXCEPTION_EXECUTE_HANDLER)")) << Text;
  }
}

TEST(X86SEHDisplay, AHandlerReadsOnlyTheLastByteStoredByTheFilter) {
  for (bool Overlap : {false, true}) {
    SCOPED_TRACE(Overlap);
    Frame F;
    F.prologue();
    F.bytes({0xc6, 0x45, 0xe4, 7}); // mov byte ptr [ebp - 28], 7
    F.level(0);
    F.addToArgument(1);
    F.level(-1);
    const size_t Past = F.jumpForward();
    const va_t Filter = F.here();
    // mov dword ptr [ebp - 32], 0x12345678; mov eax, 1; ret
    F.bytes({0xc7, 0x45, 0xe0, 0x78, 0x56, 0x34, 0x12, 0xb8, 1, 0, 0, 0, 0xc3});
    const va_t Handler = F.here();
    F.bytes({0x8b, 0x65, 0xe8});
    // Read byte 3 of that word or the first byte of the next word.
    F.bytes({0x0f, 0xb6, 0x4d, uint8_t(Overlap ? 0xe3 : 0xe4)});
    F.bytes({0x8b, 0x45, 8, 0x01, 0x08}); // add [arg0], ecx
    F.level(-1);
    F.landJump(Past);
    F.epilogue();
    F.scope(-1, Filter, Handler);
    const auto Text = decompileGuarded(F.build());
    const size_t At = Text.find("__except (");
    ASSERT_NE(At, std::string::npos) << Text;
    const auto Line = Text.substr(At, Text.find('\n', At) - At);
    EXPECT_EQ(has(Line, "0x12345678"), Overlap) << Text;
    EXPECT_TRUE(has(Line, "EXCEPTION_EXECUTE_HANDLER")) << Text;
  }
}

TEST(X86SEHDisplay, FilterReadingTheCodeIsGetExceptionCode) {
  const std::string Text = decompileGuarded(makeExcept([](Frame &F) {
    // mov eax, [ebp - 0x14]; mov eax, [eax]; mov ecx, [eax]; xor eax, eax;
    // cmp ecx, [ebp + 8]; sete al; ret
    F.bytes({0x8b, 0x45, 0xec, 0x8b, 0x00, 0x8b, 0x08, 0x33, 0xc0, 0x3b, 0x4d,
             0x08, 0x0f, 0x94, 0xc0, 0xc3});
  }));
  EXPECT_TRUE(has(Text, "__except (")) << Text;
  EXPECT_TRUE(has(Text, "GetExceptionCode()")) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
  EXPECT_FALSE(has(Text, "stack_storage")) << Text;
}

TEST(X86SEHDisplay, FilterThatCallsPassesGetExceptionInformation) {
  const std::string Text = decompileGuarded(makeExcept([](Frame &F) {
    // mov eax, [ebp - 0x14]; push eax; call other; add esp, 4; ret
    F.bytes({0x8b, 0x45, 0xec, 0x50});
    F.call(kOther);
    F.bytes({0x83, 0xc4, 0x04, 0xc3});
  }));
  EXPECT_TRUE(has(Text, "__except (other(")) << Text;
  EXPECT_TRUE(has(Text, "GetExceptionInformation()")) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
}

TEST(X86SEHDisplay, FilterThatWritesPrintsTheWriteBeforeItsValue) {
  const std::string Text = decompileGuarded(makeExcept([](Frame &F) {
    // mov eax, [ebp + 8]; add dword ptr [eax], 8; mov eax, 1; ret
    F.addToArgument(8);
    F.bytes({0xb8, 1, 0, 0, 0, 0xc3});
  }));
  const size_t At = Text.find("__except (");
  ASSERT_NE(At, std::string::npos) << Text;
  const std::string Filter = Text.substr(At, Text.find('\n', At) - At);
  EXPECT_TRUE(has(Filter, " + 8")) << Filter;
  EXPECT_TRUE(has(Filter, ", EXCEPTION_EXECUTE_HANDLER)")) << Filter;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
}

// clang-cl's frame, whose handler comes back to its own EBP and whose filter is
// a function reading what the runtime left in EBP:
// __try { other(); } __except (other(GetExceptionInformation())) { *arg0 += 2;
// }
TEST(X86SEHDisplay, AFrameWithItsRecordInSlotsPrintsItsTry) {
  Frame F;
  F.slotPrologue();
  F.slotLevel(0);
  F.bytes({0x6a, 0x01}); // push 1
  F.call(kOther);
  F.bytes({0x83, 0xc4, 0x04}); // add esp, 4
  F.slotLevel(-1);
  const size_t Past = F.jumpForward();
  const va_t Handler = F.here();
  F.bytes(
      {0x8b, 0x65, 0xe8, 0x83, 0xc5, 0x0c}); // mov esp, [ebp-0x18]; add ebp, 12
  F.slotLevel(-1);
  F.addToArgument(2);
  F.landJump(Past);
  F.slotEpilogue();
  const va_t Filter = F.here();
  // push ebp; mov ebp, esp; mov eax, [ebp]; mov eax, [eax - 0x14]; push eax;
  // call other; add esp, 4; pop ebp; ret
  F.bytes({0x55, 0x89, 0xe5, 0x8b, 0x45, 0x00, 0x8b, 0x40, 0xec, 0x50});
  F.call(kOther);
  F.bytes({0x83, 0xc4, 0x04, 0x5d, 0xc3});
  F.scope(-1, Filter, Handler);
  const std::string Text = decompileGuarded(F.build());
  EXPECT_TRUE(has(Text, "__try {")) << Text;
  EXPECT_TRUE(has(Text, "__except (other(")) << Text;
  EXPECT_TRUE(has(Text, "GetExceptionInformation()")) << Text;
  EXPECT_TRUE(has(Text, " + 2")) << Text;
  // None of the frame's upkeep is left, and nothing of the runtime's stack.
  EXPECT_FALSE(has(Text, "fs_i32")) << Text;
  EXPECT_FALSE(has(Text, "__readfsdword")) << Text;
  EXPECT_FALSE(has(Text, "unknown register")) << Text;
  EXPECT_FALSE(has(Text, "unstructured")) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
}

// The body of a clang-cl `__finally` is a function of its own, which the
// handler calls saying the unwind and the normal path calls saying not:
// __try { other(); } __finally { other(AbnormalTermination(), frame); }
TEST(X86SEHDisplay, AnOutlinedFinallyIsOneCallInItsClause) {
  Frame F;
  F.slotPrologue();
  F.slotLevel(0);
  F.bytes({0x6a, 0x01}); // push 1
  F.call(kOther);
  F.bytes({0x83, 0xc4, 0x04}); // add esp, 4
  F.slotLevel(-1);
  F.bytes({0x31, 0xc9, 0x89, 0xea}); // xor ecx, ecx; mov edx, ebp
  const size_t Normal = F.callForward();
  F.slotEpilogue();
  const va_t Handler = F.here();
  // push ebp; sub esp, 0x10; add ebp, 12; mov ecx, 1; mov edx, ebp; call body;
  // add esp, 0x10; pop ebp; ret
  F.bytes(
      {0x55, 0x83, 0xec, 0x10, 0x83, 0xc5, 0x0c, 0xb9, 1, 0, 0, 0, 0x89, 0xea});
  const size_t Unwind = F.callForward();
  F.bytes({0x83, 0xc4, 0x10, 0x5d, 0xc3});
  // add dword ptr [edx - 0x28], ecx; ret
  F.landCall(Normal);
  F.landCall(Unwind);
  F.bytes({0x01, 0x4a, 0xd8, 0xc3});
  F.scope(-1, 0, Handler);
  const std::string Text = decompileGuarded(F.build());
  EXPECT_TRUE(has(Text, "__try {")) << Text;
  const std::string Clause = finallyClause(Text);
  EXPECT_TRUE(has(Clause, "/* finally handler @ 0x")) << Text;
  EXPECT_TRUE(has(Clause, "AbnormalTermination()")) << Text;
  // The try's own call stays, and the normal path's is what the clause says.
  EXPECT_EQ(count(Text, "other("), 1u) << Text;
  EXPECT_EQ(count(Text, "AbnormalTermination()"), 1u) << Text;
  EXPECT_EQ(count(Text, "sub_"), 1u) << Text;
  EXPECT_FALSE(has(Text, "unknown register")) << Text;
  EXPECT_FALSE(has(Clause, "return")) << Text;
}

TEST(X86SEHDisplay, OnlyTheOutlinedCallOnTheWayOutRunsTheClause) {
  enum class BeforeCall { None, Divide, Loop };
  for (const auto Before :
       {BeforeCall::None, BeforeCall::Divide, BeforeCall::Loop}) {
    SCOPED_TRACE(int(Before));
    Frame F;
    F.slotPrologue();
    F.slotLevel(0);
    F.bytes({0x6a, 0x01});
    F.call(kOther);
    F.bytes({0x83, 0xc4, 0x04});
    F.slotLevel(-1);
    if (Before == BeforeCall::Divide)
      F.bytes({0xf7, 0xf1}); // div ecx
    if (Before == BeforeCall::Loop)
      F.bytes({0x85, 0xc0, 0x75, 0xfc}); // test eax, eax; jne back
    F.bytes({0x31, 0xc9, 0x89, 0xea});   // xor ecx, ecx; mov edx, ebp
    const va_t Leaving = F.here();
    const size_t Normal = F.callForward();
    // The very same callee and arguments, but now the caller returns EAX.
    F.bytes({0x31, 0xc9, 0x89, 0xea});
    const va_t Later = F.here();
    const size_t Ordinary = F.callForward();
    F.slotEpilogue();
    const va_t Handler = F.here();
    F.bytes({0x55, 0x83, 0xec, 0x10, 0x83, 0xc5, 0x0c, 0xb9, 1, 0, 0, 0, 0x89,
             0xea});
    const va_t DuringUnwind = F.here();
    const size_t Unwind = F.callForward();
    F.bytes({0x83, 0xc4, 0x10, 0x5d, 0xc3});
    F.landCall(Normal);
    F.landCall(Ordinary);
    F.landCall(Unwind);
    F.bytes({0x01, 0x4a, 0xd8, 0x8b, 0x42, 0xd8, 0xc3});
    F.scope(-1, 0, Handler);
    const auto Img = F.build();
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    const auto R = Pipeline().run(Img, Ctx, Opts);
    ASSERT_TRUE(R.Success) << R.Error;
    const auto Entry = llvm::find_if(
        R.LowFuncs, [](const LowFunc &Low) { return Low.Entry == kText; });
    ASSERT_NE(Entry, R.LowFuncs.end());
    ASSERT_TRUE(Entry->RegistrationStates &&
                Entry->RegistrationStates->Display);
    const auto &Facts = *Entry->RegistrationStates->Display;
    EXPECT_TRUE(Facts.NoValueCalls.count(DuringUnwind));
    EXPECT_FALSE(Facts.NoValueCalls.count(Later));
    EXPECT_FALSE(Facts.OutlinedCalls.count(Later));
    EXPECT_EQ(Facts.NoValueCalls.count(Leaving), Before == BeforeCall::None);
    EXPECT_EQ(Facts.OutlinedCalls.count(Leaving), Before == BeforeCall::None);
    EXPECT_EQ(Facts.UnwindOnlyBodies.count(Handler),
              Before != BeforeCall::None);
  }
}

// __try { other(); } __finally { }: the clause keeps its address, and says with
// an empty statement that it does nothing.
TEST(X86SEHDisplay, AFinallyThatDoesNothingKeepsItsAddress) {
  Frame F;
  F.prologue();
  F.level(0);
  F.bytes({0x6a, 0x01}); // push 1
  F.call(kOther);
  F.bytes({0x83, 0xc4, 0x04}); // add esp, 4
  F.level(-1);
  const size_t ToBody = F.callForward();
  const size_t ToEnd = F.jumpForward();
  const va_t Body = F.here();
  F.landCall(ToBody);
  F.bytes({0xc3});
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, 0, Body);
  const std::string Text = decompileGuarded(F.build());
  const std::string Clause = finallyClause(Text);
  EXPECT_TRUE(has(Clause, "/* finally handler @ 0x")) << Text;
  EXPECT_TRUE(has(Clause, ";\n")) << Text;
  // Its `call` went with it.
  EXPECT_FALSE(has(Text, "sub_")) << Text;
}

// A `push ecx` that makes room for a local is no parameter, so a filter's call
// of such a function passes what it pushes and nothing else.
TEST(X86SEHDisplay, APushThatMakesRoomIsNoArgument) {
  Frame F;
  F.prologue();
  F.level(0);
  F.addToArgument(1);
  F.level(-1);
  const size_t Past = F.jumpForward();
  // int callee(void *p) { int local = p != 0; return local; }
  const va_t Callee = F.here();
  // push ebp; mov ebp, esp; push ecx; xor eax, eax; cmp [ebp + 8], eax;
  // setne al; mov [ebp - 4], eax; mov eax, [ebp - 4]; mov esp, ebp; pop ebp;
  // ret
  F.bytes({0x55, 0x8b, 0xec, 0x51, 0x33, 0xc0, 0x39, 0x45, 0x08, 0x0f, 0x95,
           0xc0, 0x89, 0x45, 0xfc, 0x8b, 0x45, 0xfc, 0x8b, 0xe5, 0x5d, 0xc3});
  const va_t Filter = F.here();
  // The register is set before the call, as a caller's code leaves it:
  // mov ecx, [ebp - 0x14]; push ecx; call callee; add esp, 4; ret
  F.bytes({0x8b, 0x4d, 0xec, 0x51});
  F.call(Callee);
  F.bytes({0x83, 0xc4, 0x04, 0xc3});
  const va_t Handler = F.here();
  F.bytes({0x8b, 0x65, 0xe8});
  F.level(-1);
  F.landJump(Past);
  F.epilogue();
  F.scope(-1, Filter, Handler);
  const std::string Text = decompileGuarded(F.build());
  const size_t At = Text.find("__except (");
  ASSERT_NE(At, std::string::npos) << Text;
  const std::string Value = Text.substr(At, Text.find('\n', At) - At);
  EXPECT_TRUE(has(Value, "(GetExceptionInformation()))")) << Text;
  EXPECT_EQ(count(Value, "GetExceptionInformation()"), 1u) << Text;
}

// __except (other(1), EXCEPTION_CONTINUE_SEARCH)
TEST(X86SEHDisplay, FilterKeepsACallWhoseValueNothingReads) {
  const std::string Text = decompileGuarded(makeExcept([](Frame &F) {
    // push 1; call other; add esp, 4; xor eax, eax; ret
    F.bytes({0x6a, 0x01});
    F.call(kOther);
    F.bytes({0x83, 0xc4, 0x04, 0x33, 0xc0, 0xc3});
  }));
  const size_t At = Text.find("__except (");
  ASSERT_NE(At, std::string::npos) << Text;
  const std::string Filter = Text.substr(At, Text.find('\n', At) - At);
  EXPECT_TRUE(has(Filter, "other(")) << Text;
  EXPECT_TRUE(has(Filter, "EXCEPTION_CONTINUE_SEARCH")) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
}

// __except (other(1), other(2), EXCEPTION_EXECUTE_HANDLER)
TEST(X86SEHDisplay, FilterRunsItsCallsInOrder) {
  const std::string Text = decompileGuarded(makeExcept([](Frame &F) {
    // push 1; call other; add esp, 4; push 2; call other; add esp, 4;
    // mov eax, 1; ret
    F.bytes({0x6a, 0x01});
    F.call(kOther);
    F.bytes({0x83, 0xc4, 0x04, 0x6a, 0x02});
    F.call(kOther);
    F.bytes({0x83, 0xc4, 0x04, 0xb8, 1, 0, 0, 0, 0xc3});
  }));
  const size_t At = Text.find("__except (");
  ASSERT_NE(At, std::string::npos) << Text;
  const std::string Filter = Text.substr(At, Text.find('\n', At) - At);
  EXPECT_EQ(count(Filter, "other("), 2u) << Text;
  EXPECT_LT(Filter.find("other(1"), Filter.find("other(2")) << Text;
  EXPECT_TRUE(has(Filter, "EXCEPTION_EXECUTE_HANDLER")) << Text;
}

// The first call's result lives across the second. Store it before the
// second call and make the saved result the disposition of the filter.
TEST(X86SEHDisplay, FilterCannotReorderCalls) {
  const std::string Text = decompileGuarded(makeExcept([](Frame &F) {
    // push 1; call other; add esp, 4; mov esi, eax; push 2; call other;
    // add esp, 4; mov eax, esi; ret
    F.bytes({0x6a, 0x01});
    F.call(kOther);
    F.bytes({0x83, 0xc4, 0x04, 0x8b, 0xf0, 0x6a, 0x02});
    F.call(kOther);
    F.bytes({0x83, 0xc4, 0x04, 0x8b, 0xc6, 0xc3});
  }));
  const size_t At = Text.find("__except (");
  ASSERT_NE(At, std::string::npos) << Text;
  const std::string Filter = Text.substr(At, Text.find('\n', At) - At);
  EXPECT_EQ(count(Filter, "other("), 2u) << Text;
  const size_t Begin = std::string("__except (").size();
  const size_t Assign = Filter.find(" = other(1), ");
  ASSERT_NE(Assign, std::string::npos) << Text;
  ASSERT_GT(Assign, Begin) << Text;
  const std::string Saved = Filter.substr(Begin, Assign - Begin);
  EXPECT_TRUE(has(Filter, Saved + " = other(1), other(2), " + Saved + ")"))
      << Text;
}

// __try { __try { *arg0 += 1; } __finally { *arg0 += 2; } }
// __finally { *arg0 += 3; }
TEST(X86SEHDisplay, NestedLevelsNestTheirTries) {
  Frame F;
  F.prologue();
  F.level(0);
  F.level(1);
  F.addToArgument(1);
  F.level(0);
  const size_t ToInner = F.callForward();
  const size_t ToOuterEnd = F.jumpForward();
  const va_t Inner = F.here();
  F.landCall(ToInner);
  F.addToArgument(2);
  F.bytes({0xc3});
  F.landJump(ToOuterEnd);
  F.level(-1);
  const size_t ToOuter = F.callForward();
  const size_t ToEnd = F.jumpForward();
  const va_t Outer = F.here();
  F.landCall(ToOuter);
  F.addToArgument(3);
  F.bytes({0xc3});
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, 0, Outer);
  F.scope(0, 0, Inner);
  const std::string Text = decompileGuarded(F.build());
  EXPECT_EQ(count(Text, "__try {"), 2u) << Text;
  EXPECT_EQ(count(Text, "} __finally {"), 2u) << Text;
  const size_t One = Text.find("+ 1");
  const size_t Two = Text.find("+ 2");
  const size_t Three = Text.find("+ 3");
  ASSERT_NE(One, std::string::npos) << Text;
  EXPECT_LT(One, Two) << Text;
  EXPECT_LT(Two, Three) << Text;
  EXPECT_LT(Two, Text.rfind("__finally")) << Text;
  EXPECT_GT(Three, Text.rfind("__finally")) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
}

// A `return` in a `__finally`: the frame comes down in the body, so it never
// returns to its `call` and what the compiler left after that runs nowhere.
TEST(X86SEHDisplay, AFinallyThatLeavesTheFunctionEndsThePathOfItsCall) {
  Frame F;
  F.prologue();
  F.level(0);
  F.addToArgument(1);
  F.level(-1);
  const size_t ToBody = F.callForward();
  const size_t Dead = F.jumpForward();
  const va_t Body = F.here();
  F.landCall(ToBody);
  F.addToArgument(2);
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.epilogue();
  F.landJump(Dead);
  F.addToArgument(0x20);
  F.epilogue();
  F.scope(-1, 0, Body);
  const std::string Text = decompileGuarded(F.build());
  const size_t Finally = Text.find("__finally");
  ASSERT_NE(Finally, std::string::npos) << Text;
  EXPECT_GT(Text.find("+ 2"), Finally) << Text;
  EXPECT_EQ(count(Text, "+ 2"), 1u) << Text;
  EXPECT_FALSE(has(Text, "+ 32")) << Text;
  EXPECT_FALSE(has(Text, "0x20")) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
}

// `__leave`-free scope reached by a local whose slot happens to hold what a
// level does: only the frame's own slot is the try level.
TEST(X86SEHDisplay, AnOrdinaryLocalIsNoTryLevel) {
  Frame F;
  F.prologue();
  F.level(0);
  F.addToArgument(1);
  F.bytes({0xc7, 0x45, 0xd8, 0xff, 0xff, 0xff, 0xff}); // [ebp - 0x28] = -1
  F.addToArgument(5);
  F.level(-1);
  const size_t ToBody = F.callForward();
  const size_t ToEnd = F.jumpForward();
  const va_t Body = F.here();
  F.landCall(ToBody);
  F.addToArgument(2);
  F.bytes({0xc3});
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, 0, Body);
  const std::string Text = decompileGuarded(F.build());
  const size_t Finally = Text.find("__finally");
  ASSERT_NE(Finally, std::string::npos) << Text;
  EXPECT_LT(Text.find("+ 5"), Finally) << Text;
}

// /O2 lays a scope's code out around its handlers:
// __try { *arg0 += 1; *arg0 += 8; } __except (1) { *arg0 += 4; }
TEST(X86SEHDisplay, AScopeInPiecesIsOneTry) {
  Frame F;
  F.prologue();
  F.level(0);
  F.addToArgument(1);
  const size_t ToRest = F.jumpForward();
  const va_t Filter = F.here();
  F.bytes({0xb8, 1, 0, 0, 0, 0xc3}); // mov eax, 1; ret
  const va_t Handler = F.here();
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.addToArgument(4);
  F.level(-1);
  const size_t ToEnd = F.jumpForward();
  F.landJump(ToRest);
  F.addToArgument(8);
  F.level(-1);
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, Filter, Handler);
  const std::string Text = decompileGuarded(F.build());
  EXPECT_EQ(count(Text, "__try {"), 1u) << Text;
  const size_t Except = Text.find("__except");
  ASSERT_NE(Except, std::string::npos) << Text;
  EXPECT_LT(Text.find("+ 1"), Except) << Text;
  EXPECT_LT(Text.find("+ 8"), Except) << Text;
  EXPECT_GT(Text.find("+ 4"), Except) << Text;
}

// The scope's entry lies past code it jumps back to.
// __try { *arg0 += 1; *arg0 += 8; } __except (1) { }
TEST(X86SEHDisplay, ATryStartsWhereItIsEntered) {
  Frame F;
  F.prologue();
  const size_t ToStart = F.jumpForward();
  const va_t Tail = F.here();
  F.addToArgument(8);
  F.level(-1);
  const size_t ToEnd = F.jumpForward();
  const va_t Filter = F.here();
  F.bytes({0xb8, 1, 0, 0, 0, 0xc3}); // mov eax, 1; ret
  const va_t Handler = F.here();
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.level(-1);
  const size_t FromArm = F.jumpForward();
  F.landJump(ToStart);
  F.level(0);
  F.addToArgument(1);
  F.bytes({0xeb, static_cast<uint8_t>(Tail - (F.here() + 2))}); // jmp Tail
  F.landJump(ToEnd);
  F.landJump(FromArm);
  F.epilogue();
  F.scope(-1, Filter, Handler);
  const std::string Text = decompileGuarded(F.build());
  EXPECT_EQ(count(Text, "__try {"), 1u) << Text;
  EXPECT_FALSE(has(Text, "unstructured SEH region")) << Text;
  const size_t Try = Text.find("__try {");
  const size_t First = Text.find("+ 1");
  ASSERT_NE(First, std::string::npos) << Text;
  EXPECT_LT(Try, First) << Text;
  EXPECT_LT(First, Text.find("+ 8")) << Text;
  EXPECT_LT(Text.find("+ 8"), Text.find("__except")) << Text;
}

// The entry of the scope lies in a loop that runs under it, where no layout can
// bring it to the front of the `__try`.
TEST(X86SEHDisplay, AnEntryInsideALoopIsAJumpInTheTry) {
  Frame F;
  F.prologue();
  F.bytes({0x8b, 0x4d, 0x0c}); // mov ecx, [ebp + 0xc]
  const size_t ToEntry = F.jumpForward();
  const va_t Head = F.here();
  F.addToArgument(1);
  F.landJump(ToEntry);
  F.level(0);
  F.addToArgument(8);
  F.bytes({0x49, 0x85, 0xc9});                                  // dec; test
  F.bytes({0x75, static_cast<uint8_t>(Head - (F.here() + 2))}); // jne Head
  F.level(-1);
  const size_t ToEnd = F.jumpForward();
  const va_t Filter = F.here();
  F.bytes({0xb8, 1, 0, 0, 0, 0xc3}); // mov eax, 1; ret
  const va_t Handler = F.here();
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.level(-1);
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, Filter, Handler);
  const std::string Text = decompileGuarded(F.build());
  EXPECT_EQ(count(Text, "__try {"), 1u) << Text;
  EXPECT_FALSE(has(Text, "unstructured SEH region")) << Text;
  EXPECT_LT(Text.find("__try {"), Text.find("+ 8")) << Text;
  EXPECT_LT(Text.find("+ 8"), Text.find("__except")) << Text;
}

// __try { __try { *arg0 += 1; } __except (1) { } } __finally { *arg0 += 2; }
TEST(X86SEHDisplay, AnArmThatDoesNothingJumpsNowhere) {
  Frame F;
  F.prologue();
  F.level(0);
  F.level(1);
  F.addToArgument(1);
  F.level(0);
  const size_t ToEnd = F.jumpForward();
  const va_t Filter = F.here();
  F.bytes({0xb8, 1, 0, 0, 0, 0xc3}); // mov eax, 1; ret
  const va_t Handler = F.here();
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.level(0);
  F.landJump(ToEnd);
  F.level(-1);
  const size_t ToBody = F.callForward();
  const size_t ToReturn = F.jumpForward();
  const va_t Body = F.here();
  F.landCall(ToBody);
  F.addToArgument(2);
  F.bytes({0xc3});
  F.landJump(ToReturn);
  F.epilogue();
  F.scope(-1, 0, Body);
  F.scope(0, Filter, Handler);
  const std::string Text = decompileGuarded(F.build());
  EXPECT_TRUE(has(Text, "__except (EXCEPTION_EXECUTE_HANDLER)")) << Text;
  EXPECT_FALSE(has(Text, "goto")) << Text;
}

// __try { *arg0 += 1; } __finally { *arg0 += 2; goto t; } t: *arg0 += 16;
TEST(X86SEHDisplay, AJumpOutOfAFinallyStaysAJump) {
  Frame F;
  F.prologue();
  F.level(0);
  F.addToArgument(1);
  F.level(-1);
  const size_t ToBody = F.callForward();
  const size_t Dead = F.jumpForward();
  const va_t Body = F.here();
  F.landCall(ToBody);
  F.addToArgument(2);
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.level(-1);
  const size_t Out = F.jumpForward();
  F.bytes({0xc3});
  F.landJump(Out);
  F.addToArgument(0x10);
  F.landJump(Dead);
  F.epilogue();
  F.scope(-1, 0, Body);
  const std::string Text = decompileGuarded(F.build());
  const size_t Finally = Text.find("__finally");
  ASSERT_NE(Finally, std::string::npos) << Text;
  const size_t Added = Text.find("+ 2");
  ASSERT_NE(Added, std::string::npos) << Text;
  EXPECT_GT(Added, Finally) << Text;
  // A jump out of a `__finally` stops an unwind: it is what the source says
  // even where the code it lands on comes next.
  const size_t Jump = Text.find("goto ", Added);
  ASSERT_NE(Jump, std::string::npos) << Text;
  const size_t After = Text.find("+ 0x10");
  ASSERT_NE(After, std::string::npos) << Text;
  EXPECT_LT(Jump, After) << Text;
  EXPECT_NE(Text.find("}", Jump), std::string::npos) << Text;
  EXPECT_LT(Text.find("}", Jump), After) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
}

// __try { other(); } __except (1) { if (other() == 0) { *arg0 += 2; goto out; }
// *arg0 += 4; } *arg0 += 8; out: ;
TEST(X86SEHDisplay, AnArmStartsAtItsHandler) {
  Frame F;
  F.prologue();
  F.level(0);
  F.call(kOther);
  F.level(-1);
  const size_t Past = F.jumpForward();
  const va_t Filter = F.here();
  F.bytes({0xb8, 1, 0, 0, 0, 0xc3});
  const va_t Handler = F.here();
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.level(-1);
  F.call(kOther);
  F.bytes({0x85, 0xc0, 0x74, 0}); // test eax, eax; je Small
  const size_t Small = F.Text.size() - 1;
  F.addToArgument(4);
  F.landJump(Past);
  F.addToArgument(8);
  const size_t Out = F.jumpForward();
  F.landJump(Small);
  F.addToArgument(2);
  F.landJump(Out);
  F.epilogue();
  F.scope(-1, Filter, Handler);
  const std::string Text = decompileGuarded(F.build());
  const size_t Arm = Text.find("__except (");
  ASSERT_NE(Arm, std::string::npos) << Text;
  // The arm's first statement is the handler's call: what the branch jumps to
  // cannot run before it.
  const size_t Call = Text.find("other(", Arm);
  const size_t Two = Text.find("+ 2", Arm);
  ASSERT_NE(Call, std::string::npos) << Text;
  ASSERT_NE(Two, std::string::npos) << Text;
  EXPECT_LT(Call, Two) << Text;
  EXPECT_TRUE(has(Text, "+ 4")) << Text;
  EXPECT_TRUE(has(Text, "+ 8")) << Text;
  EXPECT_FALSE(has(Text, "while (1)")) << Text;
}

// An arm that only sets what the code behind the region reads.
// int r; __try { r = *arg0; } __except (1) { r = 100; } return r;
TEST(X86SEHDisplay, AnArmThatOnlySetsAValueSetsIt) {
  Frame F;
  F.prologue();
  F.level(0);
  F.bytes({0x8b, 0x45, 0x08, 0x8b, 0x08}); // mov eax, [ebp + 8]; mov ecx, [eax]
  const size_t Past = F.jumpForward();
  const va_t Filter = F.here();
  F.bytes({0xb8, 1, 0, 0, 0, 0xc3});
  const va_t Handler = F.here();
  // mov esp, [ebp - 0x18]; mov ecx, 100
  F.bytes({0x8b, 0x65, 0xe8, 0xb9, 100, 0, 0, 0});
  F.landJump(Past);
  F.level(-1);
  F.bytes({0x8b, 0xc1}); // mov eax, ecx
  F.epilogue();
  F.scope(-1, Filter, Handler);
  const std::string Text = decompileGuarded(F.build());
  const size_t Arm = Text.find("__except (EXCEPTION_EXECUTE_HANDLER)");
  ASSERT_NE(Arm, std::string::npos) << Text;
  EXPECT_NE(Text.find(" = 100;", Arm), std::string::npos) << Text;
}

// The body of a call that never returns: nothing calls the clause, and the
// handler follows it directly.
// __try { *arg0 += 1; other(); } __finally { *arg0 += 2; }
TEST(X86SEHDisplay, RunningOnIntoAFinallyEndsTheTry) {
  Frame F;
  F.prologue();
  F.level(0);
  F.addToArgument(1);
  F.call(kOther);
  const va_t Body = F.here();
  F.addToArgument(2);
  F.bytes({0xc3});
  F.epilogue();
  F.scope(-1, 0, Body);
  const std::string Text = decompileGuarded(F.build());
  const size_t Finally = Text.find("__finally");
  ASSERT_NE(Finally, std::string::npos) << Text;
  EXPECT_TRUE(has(finallyClause(Text), "+ 2")) << Text;
  EXPECT_LT(Text.find("other("), Finally) << Text;
  EXPECT_FALSE(has(Text, "goto")) << Text;
}

// A loop whose test reads a register runs under the scope it is in, wherever
// the code it leaves for is, and leaving the try each time round would run the
// clause each time:
// __try { while (n) { *arg0 += 1; --n; } } __finally { *arg0 += 2; }
TEST(X86SEHDisplay, ALoopOnARegisterStaysInItsTry) {
  Frame F;
  F.prologue();
  F.bytes({0x8b, 0x4d, 0x0c}); // mov ecx, [ebp + 0xc]
  F.level(0);
  const va_t Head = F.here();
  F.bytes({0x85, 0xc9, 0x74, 0}); // test ecx, ecx; je Out
  const size_t ToOut = F.Text.size() - 1;
  F.addToArgument(1);
  F.bytes({0x49});                                              // dec ecx
  F.bytes({0xeb, static_cast<uint8_t>(Head - (F.here() + 2))}); // jmp Head
  const va_t Body = F.here();
  F.addToArgument(2);
  F.bytes({0xc3});
  F.landJump(ToOut);
  F.level(-1);
  F.call(Body);
  F.epilogue();
  F.scope(-1, 0, Body);
  const std::string Text = decompileGuarded(F.build());
  const size_t Try = Text.find("__try {");
  ASSERT_NE(Try, std::string::npos) << Text;
  const size_t Loop = Text.find("while (");
  ASSERT_NE(Loop, std::string::npos) << Text;
  EXPECT_LT(Try, Loop) << Text;
  EXPECT_EQ(count(Text, "__try {"), 1u) << Text;
  EXPECT_FALSE(has(Text, "sub_")) << Text;
  EXPECT_TRUE(has(finallyClause(Text), "+ 2")) << Text;
}

/// The analysis view of `guarded` as LLVM C prints it.
std::string analysisViewOfGuarded(const BinaryImage &Img) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.SourceProjection = Opts.LiftMode = true;
  Opts.OmitRefusedLLVMBodies = true;
  Opts.OnlyFunctionEntries.insert(kText);
  Opts.AnalysisViewEntries.insert(kText);
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  if (!Result.LlvmModule)
    return {};
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions COpts;
  COpts.EmitIncludes = false;
  COpts.TheArch = Arch::X86;
  COpts.Format = BinaryFormat::COFF;
  EXPECT_TRUE(
      LLVMCEmitter().emit(*Result.LlvmModule, OS, COpts, nullptr, &Img));
  OS.flush();
  return Source;
}

// /O2 enters a __finally on the normal path past the frame words its handler
// first reloads, `call body + 3` past `mov eax, [ebp + 8]`, where EAX holds
// that word already: the call runs as one of the body's start does.
// __try { *arg0 += 1; } __finally { *arg0 += 2; }, \p Clobber putting
// [ebp + 0xc] in EAX before the call.
BinaryImage makeInteriorFinally(bool Clobber) {
  Frame F;
  F.prologue();
  F.level(0);
  F.addToArgument(1);
  F.level(-1);
  if (Clobber)
    F.bytes({0x8b, 0x45, 0x0c}); // mov eax, [ebp + 0xc]
  const size_t ToBody = F.callForward();
  const size_t ToEnd = F.jumpForward();
  const va_t Body = F.here();
  F.bytes({0x8b, 0x45, 0x08}); // mov eax, [ebp + 8]
  F.landCall(ToBody);
  F.bytes({0x83, 0x00, 0x02}); // add dword [eax], 2
  F.bytes({0xc3});
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, 0, Body);
  return F.build();
}

TEST(X86SEHDisplay, ACallPastAReloadOfAHeldWordEntersTheFinally) {
  const std::string Text = analysisViewOfGuarded(makeInteriorFinally(false));
  EXPECT_TRUE(has(Text, "} __finally {")) << Text;
  EXPECT_FALSE(has(Text, "not lowered")) << Text;
}

// EAX holds another word at the call, so the body's start, which reloads
// [ebp + 8], is not what the call runs: the view refuses its __try.
TEST(X86SEHDisplay, ACallPastAReloadOfAnotherWordIsRefused) {
  const std::string Text = analysisViewOfGuarded(makeInteriorFinally(true));
  EXPECT_FALSE(has(Text, "} __finally {")) << Text;
  EXPECT_TRUE(has(Text, "not lowered")) << Text;
}

// The inner __finally's body leaves EAX holding [ebp + 8], which it reloads
// first, so the outer one's call past that reload holds its word too:
// __try { __try { *arg0 += 1; } __finally { *arg0 += 2; } }
// __finally { *arg0 += 4; }
TEST(X86SEHDisplay, ACallPastAReloadAfterAnotherBodyEntersTheFinally) {
  Frame F;
  F.prologue();
  F.level(0);
  F.level(1);
  F.addToArgument(1);
  F.level(0);
  const size_t ToInner = F.callForward();
  F.level(-1);
  const size_t ToOuter = F.callForward();
  const size_t ToEnd = F.jumpForward();
  const va_t Inner = F.here();
  F.landCall(ToInner);
  F.addToArgument(2);
  F.bytes({0xc3});
  const va_t Outer = F.here();
  F.bytes({0x8b, 0x45, 0x08}); // mov eax, [ebp + 8]
  F.landCall(ToOuter);
  F.bytes({0x83, 0x00, 0x04}); // add dword [eax], 4
  F.bytes({0xc3});
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, 0, Outer);
  F.scope(0, 0, Inner);
  const std::string Text = analysisViewOfGuarded(F.build());
  EXPECT_EQ(count(Text, "} __finally {"), 2u) << Text;
  EXPECT_FALSE(has(Text, "not lowered")) << Text;
}

/// `guarded` as the IR a rewrite of the image works on.
std::string rewritingViewOfGuarded(const BinaryImage &Img) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.LiftMode = true;
  Opts.NoOpt = true;
  auto Result = Pipeline().run(Img, Ctx, Opts);
  EXPECT_TRUE(Result.Success) << Result.Error;
  const auto *Function =
      Result.LlvmModule ? Result.LlvmModule->getFunction("guarded") : nullptr;
  if (!Function)
    return {};
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  Function->print(OS);
  return Text;
}

/// `*arg0 = arg1 / arg2`: mov eax, [ebp + 0xc]; cdq; idiv dword [ebp + 0x10];
/// mov ecx, [ebp + 8]; mov [ecx], eax
void divideArguments(Frame &F) {
  F.bytes(
      {0x8b, 0x45, 0x0c, 0x99, 0xf7, 0x7d, 0x10, 0x8b, 0x4d, 0x08, 0x89, 0x01});
}

/// `return arg1 / arg2`, as a filter.
void divideInFilter(Frame &F) {
  F.bytes({0x8b, 0x45, 0x0c, 0x99, 0xf7, 0x7d, 0x10, 0xc3});
}

// The processor raises the divide error where the division stands, so a
// handler of its __try takes it. A trap instruction would hand the handler
// another code, and C that calls through a variable for the assembly no code
// at all.
TEST(X86SEHDisplay, ADivisionRaisesItsErrorInsideItsTry) {
  const BinaryImage Img = makeExcept(
      [](Frame &F) {
        F.bytes({0xb8, 1, 0, 0, 0, 0xc3}); // mov eax, 1; ret
      },
      divideArguments);
  for (const std::string &Text :
       {decompileGuarded(Img), analysisViewOfGuarded(Img)}) {
    const size_t Try = Text.find("__try {");
    ASSERT_NE(Try, std::string::npos) << Text;
    const size_t Raise = Text.find("neverd_divide_error(", Try);
    ASSERT_NE(Raise, std::string::npos) << Text;
    EXPECT_LT(Raise, Text.find("__except (", Try)) << Text;
    EXPECT_FALSE(has(Text.substr(Try), "__builtin_trap()")) << Text;
    EXPECT_FALSE(has(Text.substr(Try), "(void (*)(")) << Text;
    EXPECT_EQ(count(Text, "__try {"), 1u) << Text;
  }
}

// LLVM drops the pointer to a realigned frame around inline assembly in a
// function that hands the frame to its handlers, and Clang then refuses the
// text: the assembly stays in a function of its own.
TEST(X86SEHDisplay, TheDivideErrorIsRaisedByAFunctionOfItsOwn) {
  const std::string Text =
      analysisViewOfGuarded(makeExcept(divideInFilter, divideArguments));
  const size_t Helper = Text.find("void neverd_divide_error(uint32_t");
  ASSERT_NE(Helper, std::string::npos) << Text;
  const size_t Line = Text.rfind("static ", Helper);
  ASSERT_NE(Line, std::string::npos) << Text;
  EXPECT_TRUE(has(Text.substr(Line, Helper - Line), "__noinline__")) << Text;
}

// A hardware divide can fault at the protected instruction. Its checked
// LLVM intrinsic exposes the memory and register contract to the rewrite.
TEST(X86SEHDisplay, ARewriteOfAFrameHoldsNoAssembly) {
  const std::string Text = rewritingViewOfGuarded(makeExcept(
      [](Frame &F) {
        F.bytes({0xb8, 1, 0, 0, 0, 0xc3}); // mov eax, 1; ret
      },
      divideArguments));
  EXPECT_EQ(count(Text, "@llvm.x86.sdivrem32("), 1u) << Text;
  EXPECT_FALSE(has(Text, "call void @llvm.trap()")) << Text;
  EXPECT_FALSE(has(Text, " asm ")) << Text;
}

// A filter is code of its own function, in which the divide error is as good
// as any other instruction: the __try keeps its filter.
TEST(X86SEHDisplay, AFilterThatDividesKeepsItsTry) {
  const std::string Text = analysisViewOfGuarded(makeExcept(divideInFilter));
  EXPECT_FALSE(has(Text, "not lowered")) << Text;
  EXPECT_EQ(count(Text, "__try {"), 1u) << Text;
  EXPECT_TRUE(has(Text, "neverd_divide_error(")) << Text;
}

// EAX keeps [ebp + 8] round a loop that only stores through it:
// __try { for (n = arg1; n; --n) *arg0 += 1; } __finally { *arg0 += 2; }
TEST(X86SEHDisplay, ACallPastAReloadAfterALoopEntersTheFinally) {
  Frame F;
  F.prologue();
  F.bytes({0x8b, 0x4d, 0x0c}); // mov ecx, [ebp + 0xc]
  F.bytes({0x8b, 0x45, 0x08}); // mov eax, [ebp + 8]
  F.level(0);
  const va_t Head = F.here();
  F.bytes({0x85, 0xc9, 0x74, 0}); // test ecx, ecx; je Out
  const size_t ToOut = F.Text.size() - 1;
  F.bytes({0x83, 0x00, 0x01});                                  // add [eax], 1
  F.bytes({0x49});                                              // dec ecx
  F.bytes({0xeb, static_cast<uint8_t>(Head - (F.here() + 2))}); // jmp Head
  F.landJump(ToOut);
  F.level(-1);
  const size_t ToBody = F.callForward();
  const size_t ToEnd = F.jumpForward();
  const va_t Body = F.here();
  F.bytes({0x8b, 0x45, 0x08}); // mov eax, [ebp + 8]
  F.landCall(ToBody);
  F.bytes({0x83, 0x00, 0x02}); // add dword [eax], 2
  F.bytes({0xc3});
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, 0, Body);
  const std::string Text = analysisViewOfGuarded(F.build());
  EXPECT_TRUE(has(Text, "} __finally {")) << Text;
  EXPECT_FALSE(has(Text, "not lowered")) << Text;
}

// ESI holds both words it was stored into, and the call skips the reload
// of the first: __try { a = b = 1; *arg0 += 1; }
// __finally { *arg0 += a; }
TEST(X86SEHDisplay, ACallPastAReloadOfEitherStoredWordEntersTheFinally) {
  Frame F;
  F.prologue();
  F.bytes({0xbe, 1, 0, 0, 0}); // mov esi, 1
  F.bytes({0x89, 0x75, 0xe4}); // mov [ebp - 0x1c], esi
  F.bytes({0x89, 0x75, 0xe0}); // mov [ebp - 0x20], esi
  F.level(0);
  F.addToArgument(1);
  F.level(-1);
  const size_t ToBody = F.callForward();
  const size_t ToEnd = F.jumpForward();
  const va_t Body = F.here();
  F.bytes({0x8b, 0x75, 0xe4}); // mov esi, [ebp - 0x1c]
  F.landCall(ToBody);
  F.bytes({0x8b, 0x45, 0x08}); // mov eax, [ebp + 8]
  F.bytes({0x01, 0x30});       // add [eax], esi
  F.bytes({0xc3});
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, 0, Body);
  const std::string Text = analysisViewOfGuarded(F.build());
  EXPECT_TRUE(has(Text, "} __finally {")) << Text;
  EXPECT_FALSE(has(Text, "not lowered")) << Text;
}

// A block both the try and the code before it run, at either level, ends
// in a quiet reset of the level, which cannot raise: each level's copy runs
// it the same. Before, the quiet part's level kept the block from its copies.
// if (arg0) { __try_level = 0; } *arg0 += 1; __try_level = -1;
TEST(X86SEHDisplay, ASharedBlockEndingInAQuietResetGetsItsCopies) {
  Frame F;
  F.prologue();
  F.bytes({0x8b, 0x45, 0x08, 0x85, 0xc0, 0x74, 0}); // mov eax, [ebp + 8]
                                                    // test eax, eax; je
  const size_t ToCommon = F.Text.size() - 1;
  F.level(0);
  F.landJump(ToCommon);
  F.bytes({0x83, 0x00, 0x01}); // add dword [eax], 1
  F.level(-1);
  const size_t ToEnd = F.jumpForward();
  const va_t Filter = F.here();
  F.bytes({0xb8, 1, 0, 0, 0, 0xc3}); // mov eax, 1; ret
  const va_t Handler = F.here();
  F.bytes({0x8b, 0x65, 0xe8}); // mov esp, [ebp - 0x18]
  F.addToArgument(4);
  F.level(-1);
  F.landJump(ToEnd);
  F.epilogue();
  F.scope(-1, Filter, Handler);
  const std::string Text = analysisViewOfGuarded(F.build());
  EXPECT_TRUE(has(Text, "__try {")) << Text;
  EXPECT_FALSE(has(Text, "not lowered")) << Text;
}

} // namespace
