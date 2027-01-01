//===- FunctionAdmissionTests.cpp - Decoded function admission
//-------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Function discovery, unwind metadata and strict instruction admission.
///
//===----------------------------------------------------------------------===//

#include "../lib/ir/low/FuncDetectorDetail.h"
#include "gtest/gtest.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionInfo.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"

#include <cstdint>
#include <functional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace {

BinaryImage makeCodeFixture(va_t Entry, std::vector<uint8_t> Bytes) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Segment Seg;
  Seg.VA = Entry;
  Seg.Size = Bytes.size();
  Seg.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Seg.Data = std::move(Bytes);
  Img.Segments.push_back(std::move(Seg));
  return Img;
}

TEST(FunctionAdmission, GuessedEntriesKeepOnlyUnconfirmedAddresses) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  const auto Guess = [&](va_t A) {
    Symbol S = Symbol::makeFunc(A);
    S.IsBoundaryGuess = true;
    Img.Symbols.push_back(std::move(S));
  };
  for (va_t A : {0x1000, 0x1010, 0x1020, 0x1030, 0x1040, 0x1050, 0x1060})
    Guess(A);
  // This symbol was renamed in place. The preceding aliases still have
  // their automatic names, even where a real symbol follows them later.
  Img.Symbols.back().Name = "renamed";
  Guess(0x1010);
  Img.Symbols.push_back(Symbol::makeFunc(0x1010));
  Guess(0x1020);
  Img.Symbols.push_back(Symbol::makeFunc(0x1070));
  Img.Symbols.push_back(Symbol::makeFunc(0x1020));
  Img.Exports.emplace_back().Addr = 0x1030;
  Img.KnownCodeRanges = {{0x1040, 0x1048}, {0x1040, 0x1050}, {0x1050, 0x1058}};
  Img.ContinuationCodeStarts.insert(0x1050);
  EXPECT_EQ(Img.boundaryGuessFunctionStarts(),
            (std::set<va_t>{0x1000, 0x1050}));
  Img.CodeNamedFunctionStarts.insert(0x1000);
  EXPECT_EQ(Img.boundaryGuessFunctionStarts(), (std::set<va_t>{0x1050}));

  Img.Arch = Arch::ARM;
  Img.Mode = InstructionMode::Thumb;
  Guess(0x1001);
  EXPECT_EQ(Img.boundaryGuessFunctionStarts(), (std::set<va_t>{0x1050}));
}

TEST(FunctionAdmission, CallTargetsKeepTheirOrderAcrossSparseAndDenseSweeps) {
  const auto Check = [](std::vector<va_t> Targets) {
    const std::set<va_t> Expected(Targets.begin(), Targets.end());
    func_detect_detail::sortUniqueCallTargets(Targets);
    EXPECT_TRUE(llvm::equal(Targets, Expected));
  };
  Check({});
  Check({17});
  constexpr size_t Min = limits::kMinFuncScanBitmapEntries;
  for (size_t N : {Min - 1, Min, Min + 1, 2 * Min}) {
    SCOPED_TRACE(N);
    Check(std::vector<va_t>(N, 13));
    std::vector<va_t> Dense, Ordered, HighBit, Wide;
    for (size_t I = 0; I < N; ++I) {
      // The entries share low bits, but are not aligned at zero. Use
      // targets at both ends of bitmap words near the address ceiling.
      const va_t Index = (I * 37) % 129;
      Dense.push_back((InvalidVA - 2) - (Index << 12));
      Ordered.push_back(I / 3);
      HighBit.push_back(13 | (va_t(I & 1) << 63));
      Wide.push_back(I & 1 ? I : InvalidVA - 1 - I);
    }
    Check(Dense);
    Check(Ordered);
    Check(HighBit);
    Check(Wide);
    // The first decreasing pair fits. A later outlier forces the
    // comparison sort, without a range-sized allocation.
    Dense.back() = 7;
    Check(Dense);
  }
}

TEST(FunctionAdmission, CompactCallQueryUsesOnlyTheExactInstruction) {
  const uint8_t Call[] = {0xe8, 0xfb, 0xff, 0xff, 0xff, 0x90};
  const uint8_t Indirect[] = {0xff, 0xd0};
  constexpr va_t Address = 0xfffffffd;
  Decoder Dec;
  for (Arch A : {Arch::X86, Arch::X64}) {
    ASSERT_TRUE(Dec.init(A));
    DecodedInsn Original;
    ASSERT_EQ(Dec.decodeOneLight(Call, sizeof(Call), Address, Original), 5);
    const va_t Target = Dec.directCallTarget(Original);
    ASSERT_EQ(Target, Address);
    for (bool Detail : {false, true}) {
      Dec.setDetail(Detail);
      for (bool Text : {false, true}) {
        Dec.setText(Text);
        for (size_t Size = 0; Size <= sizeof(Call); ++Size)
          EXPECT_EQ(Dec.directX86CallTarget({Call, Size}, Address),
                    Size == 5 ? Target : InvalidVA);
        EXPECT_EQ(Dec.directX86CallTarget(Indirect, Address), InvalidVA);
        EXPECT_EQ(Dec.detailEnabled(), Detail);
        EXPECT_EQ(Dec.textEnabled(), Text);
        EXPECT_EQ(Dec.directCallTarget(Original), Target);
      }
    }
  }
}

TEST(FunctionAdmission, CallScanResumesAtTheRequestedBoundary) {
  constexpr va_t Base = 0x140001000;
  // The MOV immediate contains the start of another valid near CALL.
  BinaryImage Img =
      makeCodeFixture(Base, {0x90, 0xe8, 0, 0, 0, 0, 0x66, 0x0f, 0xae, 0xe8,
                             0xb8, 0xe8, 0, 0, 0, 0, 0xc3});
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  Dec.setText(false);
  Dec.setDetail(false);
  const Segment &Seg = Img.Segments.front();
  func_detect_detail::X86CallScan Scan(Img, Dec, Seg, Base, Base + Seg.Size);
  const auto Check = [&](unsigned Offset, unsigned Size, va_t Target) {
    const auto Step = Scan.step(Base + Offset);
    ASSERT_TRUE(Step);
    EXPECT_EQ(Step->Next, Base + Offset + Size);
    EXPECT_EQ(Step->Target, Target);
  };
  Check(0, 1, InvalidVA);
  // A caller requesting detail must get the CALL's actual immediate.
  Dec.setText(true);
  Dec.setDetail(true);
  Check(1, 5, Base + 6);
  Dec.setText(false);
  Dec.setDetail(false);
  Check(6, 4, InvalidVA);
  Check(10, 5, InvalidVA);
  Check(11, 5, Base + 16);
  Check(16, 1, InvalidVA);

  func_detect_detail::X86CallScan Truncated(Img, Dec, Seg, Base, Base + 4);
  const auto Step = Truncated.step(Base + 1);
  ASSERT_TRUE(Step);
  EXPECT_EQ(Step->Next, Base + 2);
  EXPECT_EQ(Step->Target, InvalidVA);
  EXPECT_FALSE(Truncated.step(Base + 4));
  EXPECT_FALSE(Truncated.step(Base + 5));
}

TEST(FunctionAdmission, CachedStepsKeepPieceEndsAndCancellationBoundaries) {
  constexpr va_t Base = 0x140001000;
  // The first piece ends in the ADD. Its remaining bytes must not start
  // the next piece. The CALL and LEA still need their operands read.
  BinaryImage Img = makeCodeFixture(
      Base, {0x90, 0x66, 0x90, 0x48, 0x83, 0xc0, 1, 0x90, 0xe8, 0, 0,
             0,    0,    0x90, 0x48, 0x8d, 5,    0, 0,    0,    0, 0xc3});
  const Segment &Seg = Img.Segments.front();
  const va_t End = Base + Seg.Size;
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  Dec.setText(false);
  Dec.setDetail(false);
  func_detect_detail::X86CallScan Scan(Img, Dec, Seg, Base, End);
  std::vector<func_detect_detail::CallScanStep> Steps;
  const auto Record = [&](const auto &Step) { Steps.push_back(Step); };

  const va_t Next = Scan.sweep(Base, Base + 4, nullptr, Record);
  ASSERT_EQ(Next, Base + 7);
  ASSERT_EQ(Steps.size(), 3u);
  EXPECT_EQ(Scan.sweep(Next, End, nullptr, Record), End);
  ASSERT_EQ(Steps.size(), 8u);
  size_t I = 0;
  for (unsigned Offset : {0, 1, 3, 7, 8, 13, 14, 21})
    EXPECT_EQ(Steps[I++].Addr, Base + Offset);
  EXPECT_EQ(Steps[4].Target, Base + 13);
  EXPECT_EQ(Steps[6].CodeTarget, Base + 21);

  Steps.clear();
  const std::function<bool()> Cancel = [&] { return Steps.size() == 2; };
  func_detect_detail::Cancellation Control{Cancel};
  EXPECT_THROW(Scan.sweep(Base, End, &Control, Record),
               func_detect_detail::DiscoveryCancelled);
  ASSERT_EQ(Steps.size(), 2u);
  EXPECT_EQ(Steps.back().Next, Base + 3);
}

TEST(FunctionAdmission, CallScanChecksSourceAndTargetAcrossSectionBoundaries) {
  constexpr va_t Base = 0x140001000;
  BinaryImage Img = makeCodeFixture(
      Base, {0x90, 0xe8, 0xfa, 0xff, 0xff, 0xff,    // call Base
             0x48, 0x8d, 0x05, 6,    0,    0,    0, // lea into data
             0xe8, 0xee, 0xff, 0xff, 0xff,          // straddles data
             0x90, 0x90, 0x48, 0x8d, 0x05, 0xe5, 0xff, 0xff, 0xff, // lea Base
             0xe8, 0xf3, 0xff, 0xff, 0xff,         // call into data
             0xe8, 0xfb, 0xff, 0xff, 0xff, 0xc3}); // call self
  const Segment &Seg = Img.Segments.front();
  const auto Add = [&](uint64_t Start, uint64_t End, SegmentFlags Flags) {
    auto &Sec = Img.Sections.emplace_back();
    Sec.VA = Base + Start;
    Sec.Size = End - Start;
    Sec.Flags = Flags;
  };
  Add(0, 16, Seg.Flags);
  Add(16, 20, SegmentFlags::Readable);
  Add(20, Seg.Size, Seg.Flags);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  for (bool Text : {false, true}) {
    SCOPED_TRACE(Text);
    Dec.setText(Text);
    for (bool Detail : {false, true}) {
      SCOPED_TRACE(Detail);
      Dec.setDetail(Detail);
      func_detect_detail::X86CallScan Scan(Img, Dec, Seg, Base,
                                           Base + Seg.Size);
      for (unsigned Offset : {0, 1, 6, 13, 18, 19, 20, 27, 32}) {
        SCOPED_TRACE(Offset);
        const auto Step = Scan.step(Base + Offset);
        ASSERT_TRUE(Step);
        EXPECT_EQ(Step->Target, Offset == 1    ? Base
                                : Offset == 32 ? Base + 32
                                               : InvalidVA);
        EXPECT_EQ(Step->CodeTarget, Offset == 20 ? Base : InvalidVA);
      }
    }
  }
}

TEST(FunctionAdmission, ASingleSweepKeepsCallsAndCodeAddresses) {
  constexpr va_t Entry = 0x140001000;
  constexpr va_t Callee = Entry + 0x20;
  constexpr va_t Callback = Entry + 0x31;
  // No symbol sizes or unwind ranges provide a second scan of this code.
  std::vector<uint8_t> Code = {0x48, 0x8d, 0x0d, 0x2a, 0,
                               0,    0,                   // lea rcx,[rip+0x2a]
                               0xe8, 0x14, 0,    0,    0, // call Callee
                               0xc3};                     // ret
  Code.resize(Callee - Entry, 0xcc);
  Code.push_back(0xc3);
  Code.resize(Callback - Entry, 0xcc);
  Code.insert(Code.end(), {0x31, 0xc0, 0xc3}); // xor eax,eax; ret
  BinaryImage Img = makeCodeFixture(Entry, Code);
  Img.Entry = Entry;
  Symbol Guess = Symbol::makeFunc(Callee);
  Guess.IsBoundaryGuess = true;
  Img.Symbols.push_back(Guess);
  BinaryImage Probed = Img;
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  const auto Entries = FuncDetector().detect(Img, Dec);
  for (va_t Target : {Callee, Callback})
    EXPECT_TRUE(llvm::any_of(Entries, [&](const auto &Function) {
      return Function.first == Target;
    }));
  EXPECT_TRUE(Img.CodeNamedFunctionStarts.contains(Callee));

  Decoder Other;
  ASSERT_TRUE(Other.init(Probed));
  const auto Checked =
      FuncDetector().detect(Probed, Other, [] { return false; });
  ASSERT_TRUE(Checked);
  EXPECT_EQ(*Checked, Entries);
  EXPECT_EQ(Probed.VerifiedFunctionEntries, Img.VerifiedFunctionEntries);
  EXPECT_EQ(Probed.CodeNamedFunctionStarts, Img.CodeNamedFunctionStarts);
}

TEST(FunctionAdmission, UnwindlessNonLeafCandidateRemainsAFunction) {
  // An exception directory need not describe every executable entry. Neither
  // a stack adjustment nor a call disproves a candidate outside its records.
  constexpr va_t Primary = 0x140001000;
  constexpr va_t NonLeaf = 0x140001010;
  constexpr va_t Leaf = 0x140001020;
  std::vector<uint8_t> Code = {0xc3};
  Code.resize(0x10, 0xcc);
  Code.insert(Code.end(), {0x53,                         // push rbx
                           0x48, 0x83, 0xec, 0x20,       // sub rsp, 20h
                           0xe8, 0x06, 0x00, 0x00, 0x00, // call Leaf
                           0x48, 0x83, 0xc4, 0x20,       // add rsp, 20h
                           0x5b, 0xc3});                 // pop rbx; ret
  ASSERT_EQ(Code.size(), 0x20u);
  Code.insert(Code.end(), {0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3}); // mov eax,1
  BinaryImage Img = makeCodeFixture(Primary, Code);
  Img.KnownCodeRanges.push_back({Primary, Primary + 1});
  for (va_t Entry : {Primary, NonLeaf, Leaf})
    Img.Symbols.push_back(Symbol::makeFunc(Entry));

  for (bool Selected : {false, true})
    for (bool Cached : {false, true}) {
      SCOPED_TRACE(Selected);
      SCOPED_TRACE(Cached);
      PipelineAnalysisCache Cache;
      for (va_t Entry : {NonLeaf, Leaf, NonLeaf}) {
        llvm::LLVMContext Ctx;
        PipelineOptions Opts;
        Opts.EmitDumpOutput = false;
        if (Selected)
          Opts.OnlyFunctionEntries.insert(Entry);
        if (Cached)
          Opts.AnalysisCache = &Cache;
        auto Result = Pipeline().run(Img, Ctx, Opts);
        ASSERT_TRUE(Result.Error.empty()) << Result.Error;
        const auto Audit = llvm::find_if(
            Result.FunctionAudits,
            [&](const PipelineFunctionAudit &A) { return A.Entry == Entry; });
        ASSERT_NE(Audit, Result.FunctionAudits.end());
        EXPECT_EQ(Audit->Disposition, PipelineFunctionDisposition::Accepted);
        EXPECT_TRUE(Audit->DecodeFailures.empty());
        EXPECT_TRUE(Audit->UnsupportedInstructions.empty());
        EXPECT_EQ(Audit->DecodedInstructions, Audit->LiftedInstructions);
        EXPECT_TRUE(llvm::any_of(Result.HighFuncs, [&](const HighFunc &F) {
          return F.Entry == Entry;
        }));
      }
    }
}

TEST(FunctionAdmission, OrderedEntryFilteringPreservesAliasesAndOwnership) {
  auto Img = makeCodeFixture(0x1000, std::vector<uint8_t>(96, 0x90));
  auto &EH = Img.ExceptionMetadata;
  const auto Add = [&](va_t Begin, RuntimeFunctionKind Kind, va_t Size) {
    ExceptionFunction F;
    F.Kind = Kind;
    F.CodeRange = {Begin, Begin + Size};
    F.ParseStatus = ExceptionParseStatus::Complete;
    EH.Functions.push_back(F);
  };
  for (va_t A : {0x1000, 0x1010, 0x1020, 0x1040, 0x1080})
    Add(A, RuntimeFunctionKind::Primary, 8);
  // The shorter chained record sorts first but has an independent primary.
  Add(0x1010, RuntimeFunctionKind::Chained, 4);
  Add(0x1030, RuntimeFunctionKind::Chained, 4);
  EH.rebuildIndex();
  Img.ContinuationCodeStarts = {0x1011, 0x1020};
  Img.DataInCode.insert(0x1040);
  for (va_t A : {0x1030, 0x1010, 0x1020, 0x1000, 0x1010, 0x1011, 0x1040})
    Img.Symbols.push_back(Symbol::makeFunc(A));
  const auto &S = Img.Symbols;
  const auto Check = [&] {
    std::vector<va_t> Expected;
    for (va_t A : EH.PrimaryFunctionEntries)
      if (A && Img.isFunctionEntryCandidateAt(A))
        Expected.push_back(A);
    EXPECT_EQ(Img.getPrimaryFunctionEntryCandidates(), Expected);
    EXPECT_EQ(Expected, (std::vector<va_t>{0x1000, 0x1010}));
  };
  Check();
  // Symbol lookup excludes fragments but does not require executable data.
  EXPECT_EQ(Img.getFunctionSymbols(),
            (std::vector<const Symbol *>{&S[3], &S[1], &S[4], &S[6]}));
  EH.Functions.back().ParseStatus = ExceptionParseStatus::Malformed;
  EXPECT_EQ(Img.getFunctionSymbols(),
            (std::vector<const Symbol *>{&S[3], &S[1], &S[4], &S[0], &S[6]}));
  EH.PossibleContinuations.reset();
  EH.Functions.back().ParseStatus = ExceptionParseStatus::Complete;
  Check();
  EXPECT_EQ(Img.getFunctionSymbols(),
            (std::vector<const Symbol *>{&S[3], &S[1], &S[4], &S[6]}));
}

TEST(FunctionAdmission, ContinuationsShareOnlyAnInstructionModeTag) {
  const auto Check = [](Arch Target, InstructionMode Mode, bool Tagged) {
    BinaryImage Img;
    Img.Arch = Target;
    Img.Mode = Mode;
    for (va_t Address : {0x1000u, 0x1001u}) {
      Img.ContinuationCodeStarts = {Address};
      EXPECT_TRUE(Img.isFunctionContinuationAt(Address));
      EXPECT_EQ(Img.isFunctionContinuationAt(Address ^ 1), Tagged);
      Img.Symbols = {Symbol::makeFunc(Address), Symbol::makeFunc(Address ^ 1)};
      EXPECT_EQ(Img.getFunctionSymbols().size(), Tagged ? 0u : 1u);
      EXPECT_FALSE(Img.isFunctionContinuationAt(0x1002));
    }
    Img.ContinuationCodeStarts.clear();
    ExceptionFunction F;
    F.Kind = RuntimeFunctionKind::Chained;
    F.CodeRange = {0x1000, 0x1020};
    Img.ExceptionMetadata.Functions.push_back(F);
    Img.ExceptionMetadata.rebuildIndex();
    EXPECT_TRUE(Img.isFunctionContinuationAt(0x1000));
    EXPECT_EQ(Img.isFunctionContinuationAt(0x1001), Tagged);
    EXPECT_FALSE(Img.isFunctionContinuationAt(0x1002));
  };
  Check(Arch::X64, InstructionMode::Default, false);
  Check(Arch::ARM, InstructionMode::ARM, false);
  Check(Arch::ARM, InstructionMode::Thumb, true);
  Check(Arch::ARM, InstructionMode::MixedARMThumb, true);
  Check(Arch::MIPS32, InstructionMode::MIPSClassic, false);
  Check(Arch::MIPS32EL, InstructionMode::MIPS16, true);
  Check(Arch::MIPS32, InstructionMode::MicroMIPS, true);
}

TEST(FunctionAdmission, UnwindRecordOrderDoesNotVetoSelectedCode) {
  constexpr va_t Primary = 0x140001000;
  constexpr va_t NonLeaf = 0x140001010;
  std::vector<uint8_t> Code = {0xc3};
  Code.resize(0x10, 0xcc);
  Code.insert(Code.end(), {0x53, 0x5b, 0xc3}); // push rbx; pop rbx; ret
  const auto DispositionOf = [&](std::vector<std::pair<va_t, va_t>> Ranges,
                                 std::set<va_t> Continuations) {
    BinaryImage Img = makeCodeFixture(Primary, Code);
    Img.KnownCodeRanges = std::move(Ranges);
    Img.ContinuationCodeStarts = std::move(Continuations);
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries.insert(NonLeaf);
    auto Result = Pipeline().run(Img, Ctx, Opts);
    for (const auto &Audit : Result.FunctionAudits)
      if (Audit.Entry == NonLeaf)
        return Audit.Disposition;
    return PipelineFunctionDisposition::Candidate;
  };
  const std::pair<va_t, va_t> Other{Primary, Primary + 1};
  const std::pair<va_t, va_t> Own{NonLeaf, NonLeaf + 3};
  // Primary and continuation records retain their ownership roles, but none
  // is required merely to decode an explicitly selected entry.
  EXPECT_EQ(DispositionOf({}, {}), PipelineFunctionDisposition::Accepted);
  EXPECT_EQ(DispositionOf({Other}, {}), PipelineFunctionDisposition::Accepted);
  EXPECT_EQ(DispositionOf({Other, Own}, {}),
            PipelineFunctionDisposition::Accepted);
  EXPECT_EQ(DispositionOf({Own, Other}, {}),
            PipelineFunctionDisposition::Accepted);
  EXPECT_EQ(DispositionOf({Other, Own}, {NonLeaf}),
            PipelineFunctionDisposition::Accepted);
  EXPECT_EQ(DispositionOf({Own, Other}, {NonLeaf}),
            PipelineFunctionDisposition::Accepted);
}

TEST(FunctionAdmission, UnwindlessJumpTargetsUseActualChunkOwnership) {
  constexpr va_t Primary = 0x140001000;
  constexpr va_t Target = Primary + 0x10;
  std::vector<uint8_t> Code = {0xe9, 0x0b, 0x00, 0x00, 0x00}; // jmp Target
  Code.resize(0x10, 0xcc);
  Code.insert(Code.end(), {0x53, 0xb8, 7, 0, 0, 0, 0x5b, 0xc3});
  Code.resize(0x30, 0xcc);
  Code.push_back(0xc3);

  for (bool Owned : {false, true})
    for (bool Guessed : {false, true}) {
      SCOPED_TRACE(Owned);
      SCOPED_TRACE(Guessed);
      BinaryImage Img = makeCodeFixture(Primary, Code);
      Img.Entry = Primary;
      Img.KnownCodeRanges.emplace_back(Primary, Primary + 5);
      Img.KnownCodeRanges.emplace_back(Primary + 0x30, Primary + 0x31);
      if (Owned) {
        ExceptionFunction Owner;
        Owner.Kind = RuntimeFunctionKind::Primary;
        Owner.ParseStatus = ExceptionParseStatus::Complete;
        Owner.CodeRange = {Primary, Primary + 5};
        Owner.FragmentRanges.push_back({Target, Target + 8});
        Img.ExceptionMetadata.Functions.push_back(std::move(Owner));
        Img.ExceptionMetadata.rebuildIndex();
      }
      Img.Symbols.push_back(Symbol::makeFunc(Primary));
      Img.Symbols.push_back(Symbol::makeFunc(Primary + 0x30));
      Symbol TargetSymbol = Symbol::makeFunc(Target);
      TargetSymbol.IsBoundaryGuess = Guessed;
      Img.Symbols.push_back(TargetSymbol);
      llvm::LLVMContext Ctx;
      PipelineOptions Opts;
      Opts.EmitDumpOutput = false;
      auto Result = Pipeline().run(Img, Ctx, Opts);
      ASSERT_TRUE(Result.Error.empty()) << Result.Error;
      const auto Audit = llvm::find_if(
          Result.FunctionAudits,
          [&](const PipelineFunctionAudit &A) { return A.Entry == Target; });
      ASSERT_NE(Audit, Result.FunctionAudits.end());
      const bool Absorbed = Guessed && Owned;
      EXPECT_EQ(Audit->Disposition,
                Absorbed ? PipelineFunctionDisposition::AbsorbedFunctionChunk
                         : PipelineFunctionDisposition::Accepted);
      // Absorption needs the target's actual decoded instructions in its owner.
      // A padding guess alone is no proof that it belongs to the caller.
      const va_t Owner = Absorbed ? Primary : Target;
      const auto Low = llvm::find_if(
          Result.LowFuncs, [&](const LowFunc &F) { return F.Entry == Owner; });
      ASSERT_NE(Low, Result.LowFuncs.end());
      EXPECT_TRUE(Low->hasCompleteInstructionLift());
      EXPECT_TRUE(llvm::any_of(Low->Blocks, [&](const LowBlock &B) {
        return llvm::any_of(B.InstructionBoundaries,
                            [&](const LowInstructionBoundary &I) {
                              return I.Address == Target;
                            });
      }));
      EXPECT_TRUE(llvm::any_of(Result.HighFuncs, [&](const HighFunc &F) {
        return F.Entry == Owner;
      }));
    }
}

TEST(FunctionAdmission, ALeafThatDataPointsAtIsNoPartOfTheRoutineBefore) {
  // Two leaf functions with padding between them. Leaf functions have no
  // unwind record, and here no call names the second: a pointer variable
  // holds its address. That pointer once made it a block of the first one,
  // which took over its parameters, and the second function was gone.
  constexpr va_t First = 0x140001000;
  constexpr va_t Second = First + 0x10;
  constexpr va_t Variable = 0x140003000;
  std::vector<uint8_t> Code = {0x8d, 0x41, 0x01, // lea eax, [rcx+1]
                               0xc3};            // ret
  Code.resize(Second - First, 0xcc);
  Code.insert(Code.end(), {0x4c, 0x89, 0x4c, 0x24, 0x20, // mov [rsp+20h], r9
                           0x48, 0x8b, 0x44, 0x24, 0x20, // mov rax, [rsp+20h]
                           0x48, 0x03, 0x44, 0x24, 0x28, // add rax, [rsp+28h]
                           0xc3});                       // ret
  enum class Named { ByVariable, ByExport, ByCaseLabel };
  for (const Named How :
       {Named::ByVariable, Named::ByExport, Named::ByCaseLabel}) {
    SCOPED_TRACE(int(How));
    BinaryImage Img = makeCodeFixture(First, Code);
    Img.Entry = First;
    Img.Symbols.push_back(Symbol::makeFunc(First));
    Segment Data;
    Data.VA = Variable;
    Data.Size = sizeof(va_t);
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.resize(Data.Size);
    writeLE<uint64_t>(Data.Data.data(), Second);
    Img.Segments.push_back(std::move(Data));
    Img.CodePtrRelocSlots.insert(Variable);
    // Only a jump reads the slot: by itself it names no function.
    if (How != Named::ByVariable)
      Img.JumpDispatchTableSources[Variable].insert(First);
    if (How == Named::ByExport) {
      Export Exported;
      Exported.Name = "second";
      Exported.Addr = Second;
      Img.Exports.push_back(Exported);
    }
    scanPaddingBoundaries(Img);
    ASSERT_EQ(Img.Symbols.back().Addr, Second);
    ASSERT_TRUE(Img.Symbols.back().IsBoundaryGuess);
    scanDataFuncPointers(Img);
    EXPECT_EQ(Img.Symbols.back().IsBoundaryGuess, How != Named::ByVariable);
    EXPECT_EQ(Img.boundaryGuessFunctionStarts().count(Second),
              How == Named::ByCaseLabel ? 1u : 0u);
    if (How == Named::ByCaseLabel)
      continue;
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    auto Result = Pipeline().run(Img, Ctx, Opts);
    ASSERT_TRUE(Result.Error.empty()) << Result.Error;
    const auto Audit = llvm::find_if(
        Result.FunctionAudits,
        [&](const PipelineFunctionAudit &A) { return A.Entry == Second; });
    ASSERT_NE(Audit, Result.FunctionAudits.end());
    EXPECT_EQ(Audit->Disposition, PipelineFunctionDisposition::Accepted);
    const auto Owner = llvm::find_if(
        Result.LowFuncs, [&](const LowFunc &F) { return F.Entry == First; });
    ASSERT_NE(Owner, Result.LowFuncs.end());
    EXPECT_EQ(Owner->DecodedInstructionCount, 2u);
  }
}

TEST(FunctionAdmission, RepeatedPointersKeepIndependentEntryEvidence) {
  constexpr va_t Root = 0x140001000;
  constexpr va_t Slot = Root + 0x1000;
  constexpr va_t Leaf = Root + 0x10;
  constexpr va_t Label = Root + 0x20;
  constexpr va_t Continuation = Root + 0x30;
  for (auto Format : {BinaryFormat::COFF, BinaryFormat::ELF})
    for (bool TableFirst : {false, true}) {
      SCOPED_TRACE(int(Format));
      SCOPED_TRACE(TableFirst);
      auto Img = makeCodeFixture(Root, std::vector<uint8_t>(0x40, 0xc3));
      Img.Entry = Root;
      Img.Format = Format;
      Img.ContinuationCodeStarts.insert(Continuation);
      auto &Data = Img.Segments.emplace_back();
      Data.VA = Slot;
      Data.Flags = SegmentFlags::Readable;
      const auto Add = [&](va_t Target, bool Table) {
        const size_t Pos = Data.Data.size();
        Data.Data.resize(Pos + sizeof(va_t));
        writeLE<va_t>(Data.Data.data() + Pos, Target);
        Img.CodePtrRelocSlots.insert(Slot + Pos);
        if (Table)
          Img.JumpDispatchTableSources[Slot + Pos].insert(Root);
      };
      // One case label is also named by ordinary function pointers. A slot
      // in a jump table alone cannot supply that independent evidence.
      Add(Leaf, TableFirst);
      Add(Label, true);
      Add(Leaf, !TableFirst);
      Add(Continuation, false);
      Add(Leaf, false);
      Add(Label, true);
      Add(Continuation, false);
      Data.Size = Data.Data.size();

      RelocatedFunctionEntryVerifier Verify(Img);
      EXPECT_TRUE(Verify.accepts(Leaf));
      EXPECT_FALSE(Verify.accepts(Label));
      EXPECT_FALSE(Verify.accepts(Continuation));
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Img));
      const auto Entries = FuncDetector().detect(Img, Dec);
      ASSERT_EQ(Entries.size(), 2u);
      EXPECT_EQ(Entries[0].first, Root);
      EXPECT_EQ(Entries[1].first, Leaf);
    }
}

TEST(FunctionAdmission, APaddingGuessThatEndsInAFarReturnNeedsAnExit) {
  // After padding: `mov eax,1; jle <far jump>; popfq; retf`, where the jle
  // reaches a far jump through memory. A far return returns to no caller, so
  // a start that only the padding suggests needs a callable exit on a path,
  // which the far jump cannot show. A direct call to the start is evidence
  // of its own and keeps the earlier admission.
  constexpr va_t Primary = 0x140001000;
  constexpr va_t Guess = Primary + 0x20;
  for (bool Called : {false, true}) {
    SCOPED_TRACE(Called);
    std::vector<uint8_t> Code =
        Called ? std::vector<uint8_t>{0xe8, 0x1b, 0, 0, 0, 0xc3} // call; ret
               : std::vector<uint8_t>{0xc3};                     // ret
    Code.resize(0x10, 0xcc);
    Code.insert(Code.end(), {0xff, 0x2c, 0x24}); // jmp far [rsp]
    Code.resize(0x20, 0xcc);
    // mov eax,1; jle -0x17; popfq; retf
    Code.insert(Code.end(), {0xb8, 1, 0, 0, 0, 0x7e, 0xe9, 0x9d, 0xcb});
    BinaryImage Img = makeCodeFixture(Primary, Code);
    Img.Entry = Primary;
    Img.Symbols.push_back(Symbol::makeFunc(Primary));
    Symbol Padding = Symbol::makeFunc(Guess);
    Padding.IsBoundaryGuess = true;
    Img.Symbols.push_back(Padding);
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    const auto Functions = FuncDetector().detect(Img, Dec);
    EXPECT_TRUE(llvm::any_of(
        Functions, [&](const auto &F) { return F.first == Primary; }));
    EXPECT_EQ(llvm::any_of(Functions,
                           [&](const auto &F) { return F.first == Guess; }),
              Called);
  }
}

TEST(FunctionAdmission, APaddingGuessThatIsATrapIsMorePadding) {
  // `40 cc` after padding reads as a REX prefix, a prologue byte, but the
  // instruction it begins is an int3. Only a direct call makes it an entry.
  constexpr va_t Primary = 0x140001000;
  constexpr va_t Guess = Primary + 0x10;
  for (bool Called : {false, true}) {
    SCOPED_TRACE(Called);
    std::vector<uint8_t> Code =
        Called ? std::vector<uint8_t>{0xe8, 0x0b, 0, 0, 0, 0xc3} // call; ret
               : std::vector<uint8_t>{0xc3};                     // ret
    Code.resize(0x10, 0xcc);
    Code.insert(Code.end(), {0x40, 0xcc, 0xc3}); // rex int3; ret
    BinaryImage Img = makeCodeFixture(Primary, Code);
    Img.Entry = Primary;
    Img.Symbols.push_back(Symbol::makeFunc(Primary));
    Symbol Padding = Symbol::makeFunc(Guess);
    Padding.IsBoundaryGuess = true;
    Img.Symbols.push_back(Padding);
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    const auto Functions = FuncDetector().detect(Img, Dec);
    EXPECT_EQ(llvm::any_of(Functions,
                           [&](const auto &F) { return F.first == Guess; }),
              Called);
  }
}

TEST(FunctionAdmission, OnlyAnIndependentAliasConfirmsAPaddingGuess) {
  constexpr va_t First = 0x140001000;
  constexpr va_t Second = First + 0x10;
  constexpr va_t Primary = Second + 0x10;
  // Identical trap sequences, but only the first has a stated alias.
  // The entries and aliases arrive out of address order.
  std::vector<uint8_t> Code{0x40, 0xcc, 0xc3};
  Code.resize(0x10, 0xcc);
  Code.insert(Code.end(), {0x40, 0xcc, 0xc3});
  Code.resize(0x20, 0xcc);
  Code.push_back(0xc3);
  BinaryImage Img = makeCodeFixture(First, std::move(Code));
  Img.Entry = Primary;
  for (va_t Addr : {Second, First, Second, First}) {
    auto &S = Img.Symbols.emplace_back(Symbol::makeFunc(Addr));
    S.IsBoundaryGuess = true;
  }
  Img.Symbols.back().Origin = NameOrigin::Stated;
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  const auto Functions = FuncDetector().detect(Img, Dec);
  const auto Occurrences = [&](va_t Addr) {
    return llvm::count_if(Functions,
                          [&](const auto &F) { return F.first == Addr; });
  };
  EXPECT_EQ(Occurrences(First), 1);
  EXPECT_EQ(Occurrences(Second), 0);
  EXPECT_EQ(Occurrences(Primary), 1);
}

TEST(FunctionAdmission, ReferenceProbeChecksBothArmsAndKeepsDecoderSettings) {
  // A separate function takes the address of the first. Its linear probe
  // ends at the first RET, but the taken branch must decode as well.
  constexpr va_t Target = 0x140001000;
  for (bool Valid : {true, false}) {
    std::vector<uint8_t> Code{0x85, 0xff, 0x74, 1,
                              0xc3};     // test edi, edi; je +1; ret
    Code.push_back(Valid ? 0xc3 : 0x06); // ret or invalid in 64-bit mode
    Code.resize(0x10, 0xcc);
    Code.insert(Code.end(), {0x48, 0x8d, 0x05, 0xe9, 0xff, 0xff, 0xff, 0xc3});
    BinaryImage Img = makeCodeFixture(Target, std::move(Code));
    Img.Entry = Target + 0x10;
    Img.Symbols.push_back(Symbol::makeFunc(Img.Entry));
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Img));
    for (bool Text : {true, false})
      for (bool Detail : {true, false}) {
        SCOPED_TRACE(testing::Message()
                     << Valid << '/' << Text << '/' << Detail);
        Dec.setText(Text);
        Dec.setDetail(Detail);
        const auto Found = FuncDetector().detect(Img, Dec);
        EXPECT_EQ(llvm::any_of(
                      Found, [&](const auto &F) { return F.first == Target; }),
                  Valid);
        EXPECT_EQ(Dec.textEnabled(), Text);
        EXPECT_EQ(Dec.detailEnabled(), Detail);
      }
  }
}

TEST(FunctionAdmission, ALeaOfATableAfterItsRoutineTakesData) {
  // `lea r10,[rip+table]; movdqa xmm0,[r10]; ret`, padding, then a constant
  // table whose first byte decodes as no instruction, as hand-written
  // assembly keeps one in its code section. The routine has no unwind record,
  // so its range runs on to the next function, over the table. The address
  // the `lea` takes is data the routine reads, no label of its code.
  constexpr va_t Primary = 0x140001000;
  constexpr va_t Next = Primary + 0x40;
  std::vector<uint8_t> Code = {0x4c, 0x8d, 0x15, 0x19, 0,    0, 0, // lea
                               0x66, 0x41, 0x0f, 0x6f, 0x02,       // movdqa
                               0xc3};                              // ret
  Code.resize(0x20, 0x90);
  Code.insert(Code.end(), {0x06, 0x07, 0x0e, 0x16, 0x17, 0x1e, 0x1f, 0x27});
  Code.resize(0x40, 0xcc);
  Code.push_back(0xc3);
  BinaryImage Img = makeCodeFixture(Primary, Code);
  Img.Entry = Primary;
  Img.Symbols.push_back(Symbol::makeFunc(Primary));
  Img.Symbols.push_back(Symbol::makeFunc(Next));
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  auto Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Error.empty()) << Result.Error;
  const auto Audit =
      llvm::find_if(Result.FunctionAudits, [&](const PipelineFunctionAudit &A) {
        return A.Entry == Primary;
      });
  ASSERT_NE(Audit, Result.FunctionAudits.end());
  EXPECT_EQ(Audit->Disposition, PipelineFunctionDisposition::Accepted);
  EXPECT_TRUE(Audit->DecodeFailures.empty());
  const auto Low = llvm::find_if(
      Result.LowFuncs, [&](const LowFunc &F) { return F.Entry == Primary; });
  ASSERT_NE(Low, Result.LowFuncs.end());
  EXPECT_TRUE(Low->hasCompleteInstructionLift());
  EXPECT_FALSE(llvm::is_contained(Low->CodeRefTargets, Primary + 0x20));
}

TEST(FunctionAdmission, AnEntrysStraightLineCodeOwnsAGuessInItsOperand) {
  // A named leaf begins `movss xmm0, [rip+X]`, whose displacement starts
  // with 0xcc, and goes on through `jmp rax`: no walk of its code can rule
  // out another instruction stream. The padding scan reads the 0xcc byte as
  // padding and the next one as a prologue, and `xor eax, eax; ret` decodes
  // from there. The leaf's first instruction, which nothing before it can
  // decode differently, runs across that byte, so it begins no function.
  constexpr va_t Primary = 0x140001000;
  constexpr va_t Leaf = Primary + 0x10;
  constexpr va_t Guess = Leaf + 5;
  std::vector<uint8_t> Code{0xc3}; // ret
  Code.resize(0x10, 0xcc);
  // movss xmm0, [rip-0x3c3fce34]; jmp rax
  Code.insert(Code.end(), {0xf3, 0x0f, 0x10, 0x05, 0xcc, 0x31, 0xc0, 0xc3, 0xff,
                           0xe0, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc});
  BinaryImage Img = makeCodeFixture(Primary, Code);
  Img.Entry = Primary;
  Img.Symbols.push_back(Symbol::makeFunc(Primary));
  Img.Symbols.push_back(Symbol::makeFunc(Leaf));
  Symbol Padding = Symbol::makeFunc(Guess);
  Padding.IsBoundaryGuess = true;
  Img.Symbols.push_back(Padding);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img));
  const auto Functions = FuncDetector().detect(Img, Dec);
  EXPECT_TRUE(
      llvm::any_of(Functions, [&](const auto &F) { return F.first == Leaf; }));
  EXPECT_FALSE(
      llvm::any_of(Functions, [&](const auto &F) { return F.first == Guess; }));
}

TEST(FunctionAdmission, UnwindlessEntriesStillRequireCompleteDecoding) {
  constexpr va_t Primary = 0x140001000;
  constexpr va_t Broken = Primary + 0x10;
  std::vector<uint8_t> Code = {0xc3};
  Code.resize(0x10, 0xcc);
  Code.insert(Code.end(), {0x53, 0x0f}); // push rbx; truncated opcode
  BinaryImage Img = makeCodeFixture(Primary, Code);
  Img.KnownCodeRanges.emplace_back(Primary, Primary + 1);
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  Opts.OnlyFunctionEntries.insert(Broken);
  auto Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_EQ(Result.FunctionAudits.size(), 1u);
  const auto &Audit = Result.FunctionAudits.front();
  EXPECT_EQ(Audit.Disposition, PipelineFunctionDisposition::RejectedIncomplete);
  EXPECT_EQ(Audit.DecodeFailures, std::vector<va_t>{Broken + 1});
  EXPECT_TRUE(Result.LowFuncs.empty());
  EXPECT_TRUE(Result.HighFuncs.empty());
}

TEST(FunctionAdmission, NativeOutputRequiresEverySelectedEntry) {
  constexpr va_t Primary = 0x140001000;
  constexpr va_t Broken = Primary + 0x10;
  constexpr va_t Unmapped = Primary + 0x100;
  std::vector<uint8_t> Code = {0xb8, 7, 0, 0, 0, 0xc3};
  Code.resize(0x10, 0xcc);
  Code.insert(Code.end(), {0x53, 0x0f});
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Patch : {false, true})
      for (bool Cached : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << unsigned(Format) << ' ' << Patch << ' ' << Cached);
        const auto Image = [&] {
          auto Img = makeCodeFixture(Primary, Code);
          Img.Format = Format;
          return Img;
        }();
        PipelineAnalysisCache Cache;
        for (va_t Extra : {Primary, Broken, Unmapped, Primary}) {
          SCOPED_TRACE(Extra);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.NoOpt = true;
          Options.PatchMode = Patch;
          Options.LiftMode = !Patch;
          Options.OnlyFunctionEntries = {Primary, Extra};
          if (Cached)
            Options.AnalysisCache = &Cache;
          auto Result = Pipeline().run(Image, Context, Options);
          if (Extra == Primary) {
            EXPECT_TRUE(Result.Success) << Result.Error;
            EXPECT_TRUE(Result.Error.empty());
            ASSERT_TRUE(Result.LlvmModule);
          } else {
            EXPECT_FALSE(Result.Success);
            EXPECT_FALSE(Result.Error.empty());
            EXPECT_FALSE(Result.LlvmModule);
            EXPECT_NE(Result.Error.find("selected"), std::string::npos);
            if (Extra == Broken)
              EXPECT_NE(Result.Error.find("rejected-incomplete"),
                        std::string::npos);
          }
        }
      }
}

TEST(FunctionAdmission, ASelectedRejectedParentCannotExportOnlyItsCleanup) {
  constexpr va_t Cleanup = 0x401000, Parent = Cleanup + 0x10;
  std::vector<uint8_t> Code = {0xb8, 7, 0, 0, 0, 0xc3};
  Code.resize(0x10, 0xcc);
  Code.insert(Code.end(), {0x53, 0x0f});
  auto Image = makeCodeFixture(Cleanup, Code);
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Base = 0x400000;
  ExceptionFunction EH;
  EH.Kind = RuntimeFunctionKind::Primary;
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.CodeRange = {Parent, Parent + 2};
  EH.Encoding = ExceptionEncoding::X86CxxFuncInfo;
  EH.Cxx.emplace().MaxState = 1;
  EH.Cxx->UnwindMap.push_back({-1, Cleanup});
  Image.ExceptionMetadata.Functions.push_back(std::move(EH));
  Image.ExceptionMetadata.rebuildIndex();
  for (bool Lift : {false, true}) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.NoOpt = true;
    Options.LiftMode = Lift;
    Options.OnlyFunctionEntries = {Parent};
    auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(llvm::any_of(
        Result.MedFuncs, [&](const MedFunc &F) { return F.Entry == Cleanup; }));
    EXPECT_FALSE(llvm::any_of(
        Result.MedFuncs, [&](const MedFunc &F) { return F.Entry == Parent; }));
    EXPECT_EQ(Result.Success, !Lift) << Result.Error;
    if (Lift) {
      EXPECT_FALSE(Result.LlvmModule);
      EXPECT_NE(Result.Error.find("401010"), std::string::npos);
      EXPECT_NE(Result.Error.find("401011"), std::string::npos);
      EXPECT_NE(Result.Error.find("rejected-incomplete"), std::string::npos);
    }
  }
}

TEST(FunctionAdmission, SelectedLiftReportsUnsupportedInstructionSemantics) {
  constexpr va_t Entry = 0x401000;
  // FCHS reads an incoming x87 payload/tag that the typed PE32 projection
  // cannot prove. Complete decoding alone must not admit its instruction.
  auto Image = makeCodeFixture(Entry, {0xd9, 0xe0, 0xc3});
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Base = 0x400000;
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.NoOpt = true;
  Options.LiftMode = true;
  Options.OnlyFunctionEntries = {Entry};
  auto Result = Pipeline().run(Image, Context, Options);
  ASSERT_EQ(Result.FunctionAudits.size(), 1u);
  const auto &Audit = Result.FunctionAudits.front();
  EXPECT_EQ(Audit.DecodedInstructions, Audit.LiftedInstructions);
  EXPECT_TRUE(Audit.DecodeFailures.empty());
  EXPECT_EQ(Audit.UnsupportedInstructions, std::vector<va_t>{Entry});
  EXPECT_FALSE(Result.Success);
  EXPECT_FALSE(Result.LlvmModule);
  EXPECT_NE(Result.Error.find("unsupported instruction at 0x401000"),
            std::string::npos);
}

TEST(FunctionAdmission, SourceUnitOmissionsDoNotRelaxMachineAdmission) {
  constexpr va_t Leaf = 0x140001000, Entry = Leaf + 0x10;
  // An independent integer leaf and a body with a truncated instruction.
  // Unlike opaque instruction semantics, an undecoded byte cannot be retained
  // as an intrinsic by source projection.
  std::vector<uint8_t> Code = {0xb8, 5, 0, 0, 0, 0xc3};
  Code.resize(0x10, 0xcc);
  Code.insert(Code.end(), {0x53, 0x0f});
  auto Image = makeCodeFixture(Leaf, std::move(Code));
  Image.Symbols.push_back(Symbol::makeFunc(Leaf, 6));
  Image.Symbols.push_back(Symbol::makeFunc(Entry, 2));
  for (bool Source : {false, true})
    for (bool IncludeLeaf : {false, true}) {
      SCOPED_TRACE(Source);
      SCOPED_TRACE(IncludeLeaf);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.NoOpt = true;
      Options.LiftMode = true;
      Options.SourceProjection = Source;
      Options.OmitRefusedFunctions = true;
      Options.OnlyFunctionEntries = {Entry};
      if (IncludeLeaf)
        Options.OnlyFunctionEntries.insert(Leaf);
      auto Result = Pipeline().run(Image, Context, Options);
      const bool Admitted = Source && IncludeLeaf;
      EXPECT_EQ(Result.Success, Admitted) << Result.Error;
      EXPECT_EQ(bool(Result.LlvmModule), Admitted);
      const auto Rejected =
          llvm::find_if(Result.FunctionAudits, [&](const auto &Audit) {
            return Audit.Entry == Entry;
          });
      ASSERT_NE(Rejected, Result.FunctionAudits.end());
      EXPECT_EQ(Rejected->DecodeFailures, std::vector<va_t>{Entry + 1});
      EXPECT_EQ(Rejected->Disposition,
                PipelineFunctionDisposition::RejectedIncomplete);
      EXPECT_FALSE(Rejected->HasMedIR);
    }
}

} // namespace
} // namespace neverd
