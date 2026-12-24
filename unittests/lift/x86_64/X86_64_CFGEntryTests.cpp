//===- X86_64_CFGEntryTests.cpp - backward-entry CFG regressions --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"
#include "PipelineLowIRDetail.h"

#include "neverd/Limits.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/Parallel.h"

#include "llvm/IR/LLVMContext.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

using namespace neverd;

class X86_64_CFGEntry : public NeverDLiftTest {};

namespace {

fs::path testObj() { return fs::path(TEST_OBJ_DIR) / "test_backward_entry.o"; }

std::string functionDump(const std::string &Dump, const std::string &Name) {
  const std::string Header = "func " + Name + " @ ";
  size_t Begin = Dump.find(Header);
  if (Begin == std::string::npos)
    return {};
  size_t End = Dump.find("\nfunc ", Begin + Header.size());
  return Dump.substr(Begin, End == std::string::npos ? End : End - Begin);
}

size_t countOccurrences(const std::string &Text, const std::string &Needle) {
  size_t Count = 0;
  for (size_t Pos = 0; (Pos = Text.find(Needle, Pos)) != std::string::npos;
       Pos += Needle.size())
    ++Count;
  return Count;
}

std::string llvmFunction(const std::string &IR, const std::string &Name) {
  size_t Symbol = IR.find("@" + Name + "(");
  if (Symbol == std::string::npos)
    return {};
  size_t Begin = IR.rfind("define ", Symbol);
  size_t End = IR.find("\n}", Symbol);
  if (Begin == std::string::npos || End == std::string::npos)
    return {};
  return IR.substr(Begin, End + 2 - Begin);
}

struct ParsedCfg {
  uint64_t Entry = 0;
  std::map<int, uint64_t> Starts;
  std::map<int, std::vector<int>> Succs;
};

ParsedCfg parseCfg(const std::string &Dump) {
  ParsedCfg Result;
  std::smatch Match;
  const std::regex Header(R"(^func [^ ]+ @ 0x([0-9A-Fa-f]+))");
  if (std::regex_search(Dump, Match, Header))
    Result.Entry = std::stoull(Match[1].str(), nullptr, 16);

  std::stringstream Lines(Dump);
  std::string Line;
  while (std::getline(Lines, Line)) {
    int Id = -1;
    unsigned long long Start = 0;
    if (std::sscanf(Line.c_str(), "  block %d [0x%llx", &Id, &Start) != 2)
      continue;
    Result.Starts[Id] = static_cast<uint64_t>(Start);
    const std::string Prefix = "succs=[";
    size_t SuccBegin = Line.find(Prefix);
    size_t SuccEnd = SuccBegin == std::string::npos
                         ? std::string::npos
                         : Line.find(']', SuccBegin + Prefix.size());
    if (SuccEnd == std::string::npos)
      continue;
    std::stringstream SS(Line.substr(SuccBegin + Prefix.size(),
                                     SuccEnd - SuccBegin - Prefix.size()));
    std::string Field;
    while (std::getline(SS, Field, ','))
      if (!Field.empty())
        Result.Succs[Id].push_back(std::stoi(Field));
  }
  return Result;
}

LowFunc continuationBindingLowFunc() {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t ReturnVA = EntryVA + 0x20;
  constexpr va_t TargetVA = EntryVA + 0x100;

  LowFunc Low;
  Low.Entry = EntryVA;
  Low.Name = "continuation_binding";
  Low.CxxContinuationExitAnalysisComplete = true;
  LowCxxContinuationExitEvidence Evidence;
  Evidence.ReturnAddr = ReturnVA;
  Evidence.ReturnSeq = 9;
  Evidence.Targets = {TargetVA};
  Evidence.Complete = true;
  Low.CxxContinuationExits.push_back(std::move(Evidence));

  LowBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = EntryVA;
  Entry.EndAddr = EntryVA + 1;
  Entry.Succs = {2};
  LowOp Branch;
  Branch.Opcode = NdOp::BRANCH;
  Branch.Addr = EntryVA;
  Branch.Seq = 1;
  Branch.addInput(NdVar::codeAddress(ReturnVA, 8));
  Entry.Ops.push_back(std::move(Branch));

  // This empty block is deliberately retained in LowIR.  simplifyCfg removes
  // it and renumbers the RETURN block from 2 to 1 before evidence binding.
  LowBlock Removed;
  Removed.Id = 1;
  Removed.StartAddr = EntryVA + 0x10;
  Removed.EndAddr = EntryVA + 0x11;

  LowBlock Returning;
  Returning.Id = 2;
  Returning.StartAddr = ReturnVA;
  Returning.EndAddr = ReturnVA + 1;
  Returning.Preds = {0};
  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = ReturnVA;
  Return.Seq = 9;
  Return.addInput(NdVar::reg(x86reg::RAX, 8));
  Returning.Ops.push_back(std::move(Return));

  Low.Blocks.push_back(std::move(Entry));
  Low.Blocks.push_back(std::move(Removed));
  Low.Blocks.push_back(std::move(Returning));
  return Low;
}

/// \p DataLessFH4 makes the owner's tables FH4 and leaves the catch funclet
/// no handler data of its own, as MSVC /Od builds a catch block that handles
/// no exception itself; \p Named = false leaves the owner's try no handler
/// that names it.
/// Whether \p Func gives its x87 state to the instruction at \p Address.
bool handsX87StateOver(const LowFunc &Func, va_t Address) {
  return llvm::any_of(Func.Blocks, [&](const LowBlock &Block) {
    return llvm::any_of(Block.Ops, [&](const LowOp &Op) {
      return Op.Addr == Address && Op.Opcode == NdOp::INTRINSIC &&
             Op.NumInputs && Op.Inputs[0].isConst() &&
             static_cast<Intrinsic>(Op.Inputs[0].Offset) ==
                 Intrinsic::X87ContextExport;
    });
  });
}

BinaryImage continuationPipelineImage(bool ReturnAddress = true,
                                      bool DataLessFH4 = false,
                                      bool Named = true) {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t OwnerVA = EntryVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;
  constexpr va_t NativeFuncInfoVA = 0x140004000;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = EntryVA;

  Segment Text;
  Text.Name = ".text";
  Text.VA = EntryVA;
  Text.Size = 0x140;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  const std::vector<uint8_t> CatchBody =
      ReturnAddress
          ? std::vector<uint8_t>{0x48, 0x8d, 0x05, 0x19, 0x01, 0x00, 0x00, 0xc3}
          // lea rax,TargetVA; ret
          : std::vector<uint8_t>{0x31, 0xc0, 0xc3}; // xor eax,eax; ret
  std::copy(CatchBody.begin(), CatchBody.end(), Text.Data.begin());
  Text.Data[OwnerVA - EntryVA] = 0x31; // xor eax,eax; ret
  Text.Data[OwnerVA - EntryVA + 1] = 0xc0;
  Text.Data[OwnerVA - EntryVA + 2] = 0xc3;
  Text.Data[TargetVA - EntryVA] = 0xc3;
  Img.Segments.push_back(std::move(Text));

  Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = EntryVA;
  TextSection.Size = 0x140;
  TextSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(TextSection));
  Img.KnownCodeRanges.emplace_back(EntryVA, EntryVA + CatchBody.size());
  Img.KnownCodeRanges.emplace_back(OwnerVA, OwnerVA + 0x40);
  Img.Symbols.push_back(Symbol::makeFunc(EntryVA, CatchBody.size()));
  Img.Symbols.push_back(Symbol::makeFunc(OwnerVA, 0x40));

  ExceptionFunction Catch;
  Catch.CodeRange = {EntryVA, EntryVA + CatchBody.size()};
  Catch.Kind = RuntimeFunctionKind::Primary;
  Catch.Encoding = ExceptionEncoding::X64UnwindV1;
  Catch.UnwindVersion = 1;
  Catch.ParseStatus = ExceptionParseStatus::Complete;
  if (!DataLessFH4) {
    Catch.Personality = ExceptionPersonality::CxxFrameHandler3;
    Catch.Cxx.emplace();
    Catch.Cxx->NativeEncoding = CxxExceptionInfo::Encoding::FH3;
    Catch.Cxx->NativeFuncInfoVA = NativeFuncInfoVA;
    Catch.Cxx->IsSeparated = true;
    Catch.Cxx->IsCatchFunclet = true;
  }
  Img.ExceptionMetadata.Functions.push_back(std::move(Catch));

  ExceptionFunction Owner;
  Owner.CodeRange = {OwnerVA, OwnerVA + 0x40};
  Owner.Kind = RuntimeFunctionKind::Primary;
  Owner.Encoding = ExceptionEncoding::X64UnwindV1;
  Owner.UnwindVersion = 1;
  Owner.ParseStatus = ExceptionParseStatus::Complete;
  Owner.Personality = DataLessFH4 ? ExceptionPersonality::CxxFrameHandler4
                                  : ExceptionPersonality::CxxFrameHandler3;
  Owner.Cxx.emplace();
  Owner.Cxx->NativeEncoding = DataLessFH4 ? CxxExceptionInfo::Encoding::FH4
                                          : CxxExceptionInfo::Encoding::FH3;
  Owner.Cxx->NativeFuncInfoVA = NativeFuncInfoVA;
  Owner.Cxx->IsSeparated = !DataLessFH4;
  Owner.Cxx->MaxState = 2;
  // This zero-frame owner still needs a complete protected-state interval for
  // the continuation's frame certificate, just like loader-produced metadata.
  Owner.Cxx->IPMap = {{OwnerVA, 0}, {OwnerVA + 3, -1}};
  CxxUnwindAction StateZero;
  StateZero.ToState = -1;
  Owner.Cxx->UnwindMap.push_back(StateZero);
  CxxUnwindAction StateOne;
  StateOne.ToState = 0;
  Owner.Cxx->UnwindMap.push_back(StateOne);
  CxxTryBlock Try;
  Try.TryLow = 0;
  Try.TryHigh = 0;
  Try.CatchHigh = 1;
  CxxCatchHandler Handler;
  Handler.HandlerVA = EntryVA;
  if (Named)
    Try.Handlers.push_back(std::move(Handler));
  Owner.Cxx->TryBlocks.push_back(std::move(Try));
  Img.ExceptionMetadata.Functions.push_back(std::move(Owner));
  return Img;
}

} // namespace

TEST(CFGBuilderCoverage, ReportsReachableDecodeLiftAndFailures) {
  auto Build = [](std::vector<uint8_t> Bytes) {
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = 0x140000000;
    Segment Text;
    Text.VA = Img.Base + 0x1000;
    Text.Size = Bytes.size();
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data = std::move(Bytes);
    Img.Segments.push_back(std::move(Text));

    Decoder Dec;
    EXPECT_TRUE(Dec.init(Arch::X64));
    CFGBuilder Builder;
    return Builder.build(Img, Dec, Img.Base + 0x1000, "coverage_probe");
  };

  LowFunc Complete = Build({0x90, 0xc3}); // nop; ret
  EXPECT_TRUE(Complete.hasCompleteLiftCoverage());
  EXPECT_EQ(Complete.DecodedInstructionCount, 2u);
  EXPECT_EQ(Complete.LiftedInstructionCount, 2u);

  LowFunc DecodeFailure = Build({0x0f}); // truncated two-byte opcode
  EXPECT_FALSE(DecodeFailure.hasCompleteLiftCoverage());
  EXPECT_EQ(DecodeFailure.DecodedInstructionCount, 0u);
  ASSERT_EQ(DecodeFailure.DecodeFailureAddresses.size(), 1u);
  EXPECT_EQ(DecodeFailure.DecodeFailureAddresses[0], 0x140001000u);

  LowFunc TruncatedPath = Build({0xeb, 0x7f}); // jmp outside mapped code
  EXPECT_FALSE(TruncatedPath.hasCompleteLiftCoverage());
  EXPECT_EQ(TruncatedPath.DecodedInstructionCount, 1u);
  EXPECT_EQ(TruncatedPath.LiftedInstructionCount, 1u);
  ASSERT_EQ(TruncatedPath.TruncatedPathAddresses.size(), 1u);
  EXPECT_EQ(TruncatedPath.TruncatedPathAddresses[0], 0x140001081u);
}

TEST(CFGBuilderCoverage, RejectsBranchTargetsOwnedByDataInAnRXMapping) {
  constexpr va_t EntryVA = 0x5000;
  constexpr va_t DataVA = EntryVA + 0x10;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Base = EntryVA;
  Img.Entry = EntryVA;

  Segment Mapping;
  Mapping.VA = EntryVA;
  Mapping.Size = 0x11;
  Mapping.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Mapping.Data.assign(Mapping.Size, 0x90);
  Mapping.Data[0] = 0xEB;
  Mapping.Data[1] = 0x0E;                // jmp DataVA
  Mapping.Data[DataVA - EntryVA] = 0xC3; // ret-shaped data
  Img.Segments.push_back(std::move(Mapping));

  Section Code;
  Code.Name = ".text";
  Code.VA = EntryVA;
  Code.Size = 2;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Section Data;
  Data.Name = ".rodata";
  Data.VA = DataVA;
  Data.Size = 1;
  Data.Flags = SegmentFlags::Readable;
  Img.Sections.push_back(std::move(Data));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  CFGBuilder Builder;
  LowFunc Func = Builder.build(Img, Dec, EntryVA, "section_owner_probe");

  EXPECT_EQ(Func.DecodedInstructionCount, 1u);
  EXPECT_EQ(Func.LiftedInstructionCount, 1u);
  ASSERT_EQ(Func.TruncatedPathAddresses.size(), 1u);
  EXPECT_EQ(Func.TruncatedPathAddresses[0], DataVA);
}

TEST(FuncDetectorCoverage, RejectsCandidateWithUndecodableBranchArm) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Img.Base + 0x1000;

  Segment Text;
  Text.VA = Img.Entry;
  Text.Size = 0x30;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0x90);
  Text.Data[0] = 0xc3; // The trusted image entry is a complete function.

  // Executable data can accidentally spell a direct call.  Its target has a
  // valid linear fallthrough to RET, but the other conditional branch arm
  // starts with POPA, which is invalid in 64-bit mode.  A straight-line probe
  // therefore accepts a bogus function that reachable-arm validation rejects.
  Text.Data[0x10] = 0xe8;
  Text.Data[0x11] = 0x0b;
  Text.Data[0x12] = 0x00;
  Text.Data[0x13] = 0x00;
  Text.Data[0x14] = 0x00;
  Text.Data[0x20] = 0x75;
  Text.Data[0x21] = 0x02;
  Text.Data[0x22] = 0xc3;
  Text.Data[0x24] = 0x61;
  Img.Segments.push_back(std::move(Text));
  Img.KnownCodeRanges.push_back({Img.Entry, Img.Entry + 1});

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);

  ASSERT_EQ(Functions.size(), 1u);
  EXPECT_EQ(Functions[0].first, Img.Entry);
}

TEST(FuncDetectorCoverage, ForwardingJumpTargetBecomesAnEntry) {
  // GCC's frame_dummy is `endbr64; jmp register_tm_clones`, and a stripped
  // image names the target nowhere else.  The forwarder passes its caller's
  // frame on untouched, so the target is a function of its own rather than a
  // block of the forwarder.
  constexpr va_t TargetVA = 0x1000;
  constexpr va_t ForwarderVA = 0x1010;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Entry = ForwarderVA;

  Segment Text;
  Text.Name = ".text";
  Text.VA = TargetVA;
  Text.Size = 0x19;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {
      0xb8, 0x2a, 0x00, 0x00, 0x00, // mov eax, 42
      0xc3,                         // ret
      0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
      0x90, 0x90, 0x90, 0xf3, 0x0f, 0x1e, 0xfa, // endbr64
      0xe9, 0xe7, 0xff, 0xff, 0xff,             // jmp TargetVA
  };
  Img.Segments.push_back(std::move(Text));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  FuncDetector Detector;
  std::set<va_t> Entries;
  for (const auto &Function : Detector.detect(Img, Dec))
    Entries.insert(Function.first);
  EXPECT_EQ(Entries, (std::set<va_t>{TargetVA, ForwarderVA}));
  EXPECT_TRUE(Img.VerifiedFunctionEntries.count(TargetVA));

  // The forwarder's jump is then a tail call rather than a path into the
  // target's body.
  CFGBuilder Builder;
  Builder.setKnownFuncEntries(&Entries);
  const LowFunc Forwarder = Builder.build(Img, Dec, ForwarderVA, "forwarder");
  ASSERT_EQ(Forwarder.Blocks.size(), 1u);
  EXPECT_EQ(Forwarder.Blocks[0].StartAddr, ForwarderVA);
}

TEST(FuncDetectorCoverage, LeadingJumpIntoItsOwnBodyMakesNoEntry) {
  // Size-optimized code can enter a loop at its test, so the function's first
  // instruction jumps forward into the function itself.
  constexpr va_t EntryVA = 0x1000;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Entry = EntryVA;

  Segment Text;
  Text.Name = ".text";
  Text.VA = EntryVA;
  Text.Size = 0xb;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {
      0xeb, 0x03,       // jmp test
      0x48, 0xff, 0xc7, // loop: inc rdi
      0x80, 0x3f, 0x00, // test: cmp byte ptr [rdi], 0
      0x75, 0xf8,       // jne loop
      0xc3,             // ret
  };
  Img.Segments.push_back(std::move(Text));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  FuncDetector Detector;
  const auto Functions = Detector.detect(Img, Dec);
  ASSERT_EQ(Functions.size(), 1u);
  EXPECT_EQ(Functions[0].first, EntryVA);
}

TEST(FuncDetectorCoverage, DistinguishesExecutableDataExportsFromFunctions) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = Img.Base + 0x1000;

  Segment Text;
  Text.VA = Img.Entry;
  Text.Size = 0xc0;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0x90);
  Text.Data[0] = 0xc3;    // ret
  Text.Data[0x10] = 0x61; // Executable-section data, invalid in x86-64.
  Text.Data[0x20] = 0x90; // nop
  Text.Data[0x21] = 0xc3; // ret
  Img.Segments.push_back(std::move(Text));

  Export DataExport;
  DataExport.Name = "ordinary_table";
  DataExport.Addr = Img.Entry + 0x10;
  Img.Exports.push_back(std::move(DataExport));
  Export FunctionExport;
  FunctionExport.Name = "ordinary_export";
  FunctionExport.Addr = Img.Entry + 0x20;
  Img.Exports.push_back(std::move(FunctionExport));
  Export LongFunctionExport;
  LongFunctionExport.Name = "ordinary_long_export";
  LongFunctionExport.Addr = Img.Entry + 0x40;
  Img.Exports.push_back(std::move(LongFunctionExport));
  Img.Segments[0].Data[0x90] = 0xc3;
  // An exported alternate entry can legitimately lie inside an unwind range
  // whose primary start is elsewhere.  It still requires decode validation,
  // but must not be discarded solely for being inside that range.
  Img.KnownCodeRanges.push_back({Img.Entry + 0x30, Img.Entry + 0xa0});

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);

  std::map<va_t, std::string> ByEntry(Functions.begin(), Functions.end());
  EXPECT_EQ(ByEntry.size(), 3u);
  EXPECT_EQ(ByEntry.count(Img.Entry), 1u);
  EXPECT_EQ(ByEntry.count(Img.Entry + 0x10), 0u);
  EXPECT_EQ(ByEntry[Img.Entry + 0x20], "ordinary_export");
  EXPECT_EQ(ByEntry[Img.Entry + 0x40], "ordinary_long_export");
}

TEST(FuncDetectorCoverage,
     AcceptsRelocationAuthenticatedLeafWithoutAConventionalPrologue) {
  constexpr va_t ImageBase = 0x140000000;
  constexpr va_t EntryVA = ImageBase + 0x1000;
  constexpr va_t LeafVA = EntryVA + 0x20;
  constexpr va_t PointerSlotVA = ImageBase + 0x2000;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = ImageBase;
  Img.Entry = EntryVA;

  Segment Text;
  Text.Name = ".text";
  Text.VA = EntryVA;
  Text.Size = 0x30;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  Text.Data[0] = 0xc3;    // ret
  Text.Data[0x20] = 0xc2; // ret 0
  Text.Data[0x21] = 0x00;
  Text.Data[0x22] = 0x00;
  Img.Segments.push_back(std::move(Text));

  Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = EntryVA;
  TextSection.Size = 0x30;
  TextSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(TextSection));

  Segment ReadOnlyData;
  ReadOnlyData.Name = ".rdata";
  ReadOnlyData.VA = PointerSlotVA;
  ReadOnlyData.Size = sizeof(uint64_t);
  ReadOnlyData.Flags = SegmentFlags::Readable;
  ReadOnlyData.Data.resize(sizeof(uint64_t));
  writeLE<uint64_t>(ReadOnlyData.Data.data(), LeafVA);
  Img.Segments.push_back(std::move(ReadOnlyData));
  Img.CodePtrRelocSlots.insert(PointerSlotVA);

  // The leaf begins exactly where the preceding unwind range ends.  It has no
  // unwind row and no entry prologue, so the relocation is the only structural
  // evidence that its terminating instruction is a callable entry.
  Img.KnownCodeRanges.emplace_back(EntryVA, LeafVA);

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  FuncDetector Detector;
  const auto Functions = Detector.detect(Img, Dec);

  EXPECT_EQ(std::count_if(
                Functions.begin(), Functions.end(),
                [](const auto &Function) { return Function.first == LeafVA; }),
            1u);
  EXPECT_EQ(Img.VerifiedFunctionEntries.count(LeafVA), 1u);
}

TEST(CFGBuilderCoverage,
     AcceptsOnlyOwnerScopedContinuationRootsInAnAuthoritativeBody) {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t InstructionInteriorVA = EntryVA + 2;
  constexpr va_t HiddenContinuationVA = EntryVA + 0x20;
  constexpr va_t NestedKnownEntryVA = EntryVA + 0x30;
  constexpr va_t NextEntryVA = EntryVA + 0x100;

  auto MakeImage = [&]() {
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = 0x140000000;
    Img.Entry = EntryVA;

    Segment Text;
    Text.Name = ".text";
    Text.VA = EntryVA;
    Text.Size = NextEntryVA - EntryVA + 1;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0xcc);
    Text.Data[0] = 0xb8; // mov eax, 1; ret before the hidden block
    Text.Data[1] = 0x01;
    Text.Data[2] = 0x00;
    Text.Data[3] = 0x00;
    Text.Data[4] = 0x00;
    Text.Data[5] = 0xc3;
    Text.Data[HiddenContinuationVA - EntryVA] = 0xc3;
    Text.Data[NestedKnownEntryVA - EntryVA] = 0xc3;
    Text.Data[NextEntryVA - EntryVA] = 0xc3;
    Img.Segments.push_back(std::move(Text));

    Section TextSection;
    TextSection.Name = ".text";
    TextSection.VA = EntryVA;
    TextSection.Size = NextEntryVA - EntryVA + 1;
    TextSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Img.Sections.push_back(std::move(TextSection));
    return Img;
  };

  const std::set<va_t> ContinuationRoots{
      InstructionInteriorVA, HiddenContinuationVA, NestedKnownEntryVA};
  auto Build = [&](BinaryImage &Img, const std::set<va_t> *Roots) {
    Decoder Dec;
    EXPECT_TRUE(Dec.init(Arch::X64));
    CFGBuilder Builder;
    const std::set<va_t> Entries{EntryVA, NestedKnownEntryVA, NextEntryVA};
    Builder.setKnownFuncEntries(&Entries);
    Builder.setCrossFunctionContinuationRoots(Roots);
    return Builder.build(Img, Dec, EntryVA, "owner");
  };
  auto HasBlockAt = [&](const LowFunc &Function, va_t Address) {
    return std::any_of(
        Function.Blocks.begin(), Function.Blocks.end(),
        [&](const LowBlock &Block) { return Block.StartAddr == Address; });
  };

  BinaryImage Authoritative = MakeImage();
  Authoritative.KnownCodeRanges.emplace_back(EntryVA, EntryVA + 0x40);
  const LowFunc AuthoritativeFunction =
      Build(Authoritative, &ContinuationRoots);
  EXPECT_TRUE(HasBlockAt(AuthoritativeFunction, HiddenContinuationVA));
  EXPECT_FALSE(HasBlockAt(AuthoritativeFunction, InstructionInteriorVA));
  EXPECT_FALSE(HasBlockAt(AuthoritativeFunction, NestedKnownEntryVA));

  BinaryImage ImageGlobalOnly = MakeImage();
  ImageGlobalOnly.KnownCodeRanges.emplace_back(EntryVA, EntryVA + 0x40);
  ImageGlobalOnly.CodeRefTargets.insert(HiddenContinuationVA);
  EXPECT_FALSE(
      HasBlockAt(Build(ImageGlobalOnly, nullptr), HiddenContinuationVA));

  BinaryImage WeakNextEntryBoundOnly = MakeImage();
  EXPECT_FALSE(HasBlockAt(Build(WeakNextEntryBoundOnly, &ContinuationRoots),
                          HiddenContinuationVA));
}

TEST(CFGBuilderCoverage,
     ReachesAddressTakenRootsDiscoveredInsideExceptionalRoots) {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t ExceptionalRootVA = EntryVA + 0x20;
  constexpr va_t AddressTakenRootVA = EntryVA + 0x40;
  constexpr va_t EndVA = EntryVA + 0x50;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = EntryVA;

  Segment Text;
  Text.Name = ".text";
  Text.VA = EntryVA;
  Text.Size = EndVA - EntryVA;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  Text.Data[0] = 0xc3; // ret; ordinary traversal cannot reach either root
  const size_t HandlerOffset = ExceptionalRootVA - EntryVA;
  Text.Data[HandlerOffset] = 0x48; // lea rdx,[rip+disp32]
  Text.Data[HandlerOffset + 1] = 0x8d;
  Text.Data[HandlerOffset + 2] = 0x15;
  const int32_t Displacement =
      static_cast<int32_t>(AddressTakenRootVA - (ExceptionalRootVA + 7));
  writeLE<int32_t>(Text.Data.data() + HandlerOffset + 3, Displacement);
  Text.Data[HandlerOffset + 7] = 0xc3;
  Text.Data[AddressTakenRootVA - EntryVA] = 0xc3;
  Img.Segments.push_back(std::move(Text));

  Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = EntryVA;
  TextSection.Size = EndVA - EntryVA;
  TextSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(TextSection));

  ExceptionFunction EH;
  EH.CodeRange = {EntryVA, EndVA};
  EH.Kind = RuntimeFunctionKind::Primary;
  EH.Encoding = ExceptionEncoding::X64UnwindV1;
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.Personality = ExceptionPersonality::CSpecificHandler;
  EH.SEH.emplace();
  SEHScopeRecord Scope;
  Scope.GuardedRange = {EntryVA, EntryVA + 1};
  Scope.Kind = SEHScopeKind::Finally;
  Scope.FilterOrFinallyVA = ExceptionalRootVA;
  Scope.HandlerVA = ExceptionalRootVA;
  EH.SEH->Scopes.push_back(Scope);
  Img.ExceptionMetadata.Functions.push_back(std::move(EH));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  CFGBuilder Builder;
  const std::set<va_t> FunctionEntries{EntryVA};
  Builder.setKnownFuncEntries(&FunctionEntries);
  const LowFunc Function = Builder.build(Img, Dec, EntryVA, "owner");

  const auto HasBlockAt = [&](va_t Address) {
    return std::any_of(
        Function.Blocks.begin(), Function.Blocks.end(),
        [&](const LowBlock &Block) { return Block.StartAddr == Address; });
  };
  EXPECT_TRUE(HasBlockAt(ExceptionalRootVA));
  EXPECT_TRUE(HasBlockAt(AddressTakenRootVA));
}

TEST(CFGBuilderCoverage,
     BindsRelocationFreePCRelativeCodeAddressesToExactOutputs) {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t HandlerVA = EntryVA + 0x20;
  constexpr va_t OwnerEntryVA = EntryVA + 0x100;
  constexpr va_t TargetVA = EntryVA + 0x120;

  auto MakeImage = [&](bool ReturnAddress) {
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = 0x140000000;
    Img.Entry = EntryVA;

    Segment Text;
    Text.Name = ".text";
    Text.VA = EntryVA;
    Text.Size = 0x140;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0xcc);
    const std::vector<uint8_t> Prefix =
        ReturnAddress
            ? std::vector<uint8_t>{0x48, 0x8d, 0x05, 0x19,
                                   0x01, 0x00, 0x00, 0xc3}
            // lea rax,[rip+0x119]; ret
            : std::vector<uint8_t>{
                  0x48, 0x8d, 0x0d, 0x19, 0x01, 0x00,
                  0x00, 0x31, 0xc0, 0xc3}; // lea rcx,...; xor eax,eax; ret
    std::copy(Prefix.begin(), Prefix.end(), Text.Data.begin());
    Text.Data[TargetVA - EntryVA] = 0xc3;
    Img.Segments.push_back(std::move(Text));

    Section TextSection;
    TextSection.Name = ".text";
    TextSection.VA = EntryVA;
    TextSection.Size = 0x140;
    TextSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Img.Sections.push_back(std::move(TextSection));
    Img.KnownCodeRanges.emplace_back(EntryVA, EntryVA + 0x40);
    Img.KnownCodeRanges.emplace_back(OwnerEntryVA, EntryVA + 0x140);
    return Img;
  };

  const std::set<va_t> FunctionEntries{EntryVA, OwnerEntryVA};
  auto Build = [&](BinaryImage &Img) {
    Decoder Dec;
    EXPECT_TRUE(Dec.init(Arch::X64));
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&FunctionEntries);
    return Builder.build(Img, Dec, EntryVA, "code_address_source");
  };
  auto FindOccurrence = [&](const LowFunc &Function) {
    return std::find_if(
        Function.RelocatedInstructionAddressOccurrences.begin(),
        Function.RelocatedInstructionAddressOccurrences.end(),
        [&](const RelocatedInstructionAddressOccurrence &Occurrence) {
          return Occurrence.InstructionAddr == EntryVA &&
                 Occurrence.TargetVA == TargetVA &&
                 Occurrence.Authority == RelocatedInstructionAddressProofKind::
                                             X86PCRelativeCodeAddress;
        });
  };
  auto CheckOccurrence = [&](const LowFunc &Function,
                             const NdVar &ExpectedOutput) {
    auto Occurrence = FindOccurrence(Function);
    ASSERT_NE(Occurrence,
              Function.RelocatedInstructionAddressOccurrences.end());
    EXPECT_EQ(
        std::count_if(Function.RelocatedInstructionAddressOccurrences.begin(),
                      Function.RelocatedInstructionAddressOccurrences.end(),
                      [&](const RelocatedInstructionAddressOccurrence &Item) {
                        return Item.InstructionAddr == EntryVA &&
                               Item.TargetVA == TargetVA;
                      }),
        1u);
    EXPECT_EQ(Occurrence->FieldVA, InvalidVA);
    EXPECT_EQ(Occurrence->TargetOwnerVA, EntryVA);
    EXPECT_EQ(Occurrence->Width, 8u);
    EXPECT_EQ(Occurrence->Provenance, ConstantAddressProvenance::CodeAddress);
    EXPECT_TRUE(Occurrence->PCRelativeFromInstructionEnd);
    EXPECT_TRUE(Occurrence->DefinesOutput);
    EXPECT_FALSE(Occurrence->OutputMayDepend);
    EXPECT_EQ(Occurrence->OutputOpcode, NdOp::COPY);
    EXPECT_EQ(Occurrence->OutputWitness, ExpectedOutput);
    EXPECT_EQ(Occurrence->InputIndex, -1);
    EXPECT_EQ(Function.CodeRefTargets, (std::vector<va_t>{TargetVA}));

    size_t MatchingOps = 0;
    for (const LowBlock &Block : Function.Blocks)
      for (const LowOp &Op : Block.Ops)
        if (Op.Addr == Occurrence->InstructionAddr &&
            Op.Seq == Occurrence->OpSeq &&
            Op.Opcode == Occurrence->OutputOpcode &&
            Op.Output == Occurrence->OutputWitness)
          ++MatchingOps;
    EXPECT_EQ(MatchingOps, 1u);
  };

  BinaryImage PositiveImage = MakeImage(true);
  const LowFunc Positive = Build(PositiveImage);
  CheckOccurrence(Positive, NdVar::reg(x86reg::RAX, 8));
  const auto PositiveEvidence =
      pipeline_detail::collectReturnedCodeEvidenceForTesting(
          PositiveImage, {Positive}, {TargetVA});
  ASSERT_TRUE(PositiveEvidence.AnalysisComplete);
  ASSERT_EQ(PositiveEvidence.CompleteByFunction.size(), 1u);
  ASSERT_EQ(PositiveEvidence.TargetsByFunction.size(), 1u);
  EXPECT_TRUE(PositiveEvidence.CompleteByFunction.front());
  EXPECT_EQ(PositiveEvidence.TargetsByFunction.front(),
            (std::set<va_t>{TargetVA}));

  // An exceptional entry has personality-defined register/frame state and is
  // not a value-preserving predecessor of the ordinary RETURN.  Model the
  // adversarial shape that originally made an unwind self-cycle grow a fresh
  // stack epoch on every data-flow round.  A deliberately small budget proves
  // returned-code evidence follows ordinary edges only.
  LowFunc ExceptionalSelfCycle = Positive;
  ASSERT_FALSE(ExceptionalSelfCycle.Blocks.empty());
  LowBlock &EntryBlock = ExceptionalSelfCycle.Blocks.front();
  ExceptionalEdge SelfEdge;
  SelfEdge.BlockId = EntryBlock.Id;
  SelfEdge.TargetVA = EntryBlock.StartAddr;
  SelfEdge.Kind = ExceptionalEdgeKind::CxxCatch;
  EntryBlock.ExceptionalPreds.push_back(SelfEdge);
  EntryBlock.ExceptionalSuccs.push_back(SelfEdge);

  LowOp StackEpochStep;
  StackEpochStep.Opcode = NdOp::INT_SUB;
  StackEpochStep.Output = NdVar::reg(x86reg::RSP, 8);
  StackEpochStep.addInput(NdVar::reg(x86reg::RSP, 8));
  StackEpochStep.addInput(NdVar::scalar(8, 8));
  StackEpochStep.Addr = EntryVA + 7;
  StackEpochStep.Seq = 1000;
  const auto ReturnOp =
      std::find_if(EntryBlock.Ops.begin(), EntryBlock.Ops.end(),
                   [](const LowOp &Op) { return Op.Opcode == NdOp::RETURN; });
  ASSERT_NE(ReturnOp, EntryBlock.Ops.end());
  EntryBlock.Ops.insert(ReturnOp, StackEpochStep);

  const auto ExceptionalEvidence =
      pipeline_detail::collectReturnedCodeEvidenceForTesting(
          PositiveImage, {ExceptionalSelfCycle}, {TargetVA}, 64);
  ASSERT_TRUE(ExceptionalEvidence.AnalysisComplete);
  ASSERT_EQ(ExceptionalEvidence.CompleteByFunction.size(), 1u);
  ASSERT_EQ(ExceptionalEvidence.TargetsByFunction.size(), 1u);
  EXPECT_TRUE(ExceptionalEvidence.CompleteByFunction.front());
  EXPECT_EQ(ExceptionalEvidence.TargetsByFunction.front(),
            (std::set<va_t>{TargetVA}));

  BinaryImage RoleSeparatedImage = MakeImage(false);
  const std::vector<uint8_t> HandlerBytes{
      0x48, 0x8d, 0x05, 0xf9,
      0x00, 0x00, 0x00, 0xc3}; // lea rax,[rip+0xf9]; ret
  std::copy(HandlerBytes.begin(), HandlerBytes.end(),
            RoleSeparatedImage.Segments.front().Data.begin() +
                (HandlerVA - EntryVA));
  ExceptionFunction Exception;
  Exception.CodeRange = {EntryVA, EntryVA + 0x40};
  Exception.Cxx.emplace();
  CxxUnwindAction Cleanup;
  Cleanup.ActionVA = HandlerVA;
  Exception.Cxx->UnwindMap.push_back(Cleanup);
  RoleSeparatedImage.ExceptionMetadata.Functions.push_back(
      std::move(Exception));

  LowFunc RoleSeparated = Build(RoleSeparatedImage);
  CheckOccurrence(RoleSeparated, NdVar::reg(x86reg::RCX, 8));
  EXPECT_EQ(RoleSeparated.ModuleAnalysisRoots,
            (std::set<va_t>{EntryVA, HandlerVA}));
  EXPECT_EQ(RoleSeparated.OrdinaryModuleAnalysisRoots,
            (std::set<va_t>{EntryVA}));
  LowBlock *HandlerBlock = RoleSeparated.blockFor(HandlerVA);
  ASSERT_NE(HandlerBlock, nullptr);
  ExceptionalEdge HandlerSelfEdge;
  HandlerSelfEdge.BlockId = HandlerBlock->Id;
  HandlerSelfEdge.TargetVA = HandlerVA;
  HandlerSelfEdge.Kind = ExceptionalEdgeKind::CxxCleanup;
  HandlerBlock->ExceptionalPreds.push_back(HandlerSelfEdge);
  HandlerBlock->ExceptionalSuccs.push_back(HandlerSelfEdge);

  const auto RoleSeparatedEvidence =
      pipeline_detail::collectReturnedCodeEvidenceForTesting(
          RoleSeparatedImage, {RoleSeparated}, {TargetVA}, 64);
  ASSERT_TRUE(RoleSeparatedEvidence.AnalysisComplete);
  ASSERT_EQ(RoleSeparatedEvidence.CompleteByFunction.size(), 1u);
  ASSERT_EQ(RoleSeparatedEvidence.TargetsByFunction.size(), 1u);
  EXPECT_TRUE(RoleSeparatedEvidence.CompleteByFunction.front());
  EXPECT_TRUE(RoleSeparatedEvidence.TargetsByFunction.front().empty());

  // A positive role set, rather than an address blacklist, preserves a VA
  // that is both an exceptional entry and a valid ordinary continuation.
  LowFunc DualRole = RoleSeparated;
  DualRole.OrdinaryModuleAnalysisRoots.insert(HandlerVA);
  const auto DualRoleEvidence =
      pipeline_detail::collectReturnedCodeEvidenceForTesting(
          RoleSeparatedImage, {DualRole}, {TargetVA}, 64);
  ASSERT_TRUE(DualRoleEvidence.AnalysisComplete);
  ASSERT_EQ(DualRoleEvidence.CompleteByFunction.size(), 1u);
  ASSERT_EQ(DualRoleEvidence.TargetsByFunction.size(), 1u);
  EXPECT_TRUE(DualRoleEvidence.CompleteByFunction.front());
  EXPECT_EQ(DualRoleEvidence.TargetsByFunction.front(),
            (std::set<va_t>{TargetVA}));

  BinaryImage NegativeImage = MakeImage(false);
  const LowFunc Negative = Build(NegativeImage);
  CheckOccurrence(Negative, NdVar::reg(x86reg::RCX, 8));
  const auto NegativeEvidence =
      pipeline_detail::collectReturnedCodeEvidenceForTesting(
          NegativeImage, {Negative}, {TargetVA});
  ASSERT_TRUE(NegativeEvidence.AnalysisComplete);
  ASSERT_EQ(NegativeEvidence.CompleteByFunction.size(), 1u);
  ASSERT_EQ(NegativeEvidence.TargetsByFunction.size(), 1u);
  EXPECT_TRUE(NegativeEvidence.CompleteByFunction.front());
  EXPECT_TRUE(NegativeEvidence.TargetsByFunction.front().empty());
  ASSERT_EQ(NegativeEvidence.OccurrencesByFunction.size(), 1u);
  ASSERT_EQ(NegativeEvidence.OccurrencesByFunction.front().size(), 1u);
  EXPECT_TRUE(NegativeEvidence.OccurrencesByFunction.front().front().Complete);
  EXPECT_TRUE(
      NegativeEvidence.OccurrencesByFunction.front().front().Targets.empty());
}

TEST(CFGBuilderCoverage,
     KeepsReturnedCodeEvidenceSeparateForIndependentReturnOccurrences) {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t OwnerVA = EntryVA + 0x100;
  constexpr va_t FirstTargetVA = OwnerVA + 0x10;
  constexpr va_t SecondTargetVA = OwnerVA + 0x20;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = EntryVA;

  Segment Text;
  Text.Name = ".text";
  Text.VA = EntryVA;
  Text.Size = 0x140;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  const std::vector<uint8_t> Body{
      0x85, 0xc9,                               // test ecx,ecx
      0x74, 0x08,                               // je second
      0x48, 0x8d, 0x05, 0x05, 0x01, 0x00, 0x00, // lea rax,FirstTargetVA
      0xc3,                                     // ret
      0x48, 0x8d, 0x05, 0x0d, 0x01, 0x00, 0x00, // lea rax,SecondTargetVA
      0xc3};                                    // ret
  std::copy(Body.begin(), Body.end(), Text.Data.begin());
  Text.Data[FirstTargetVA - EntryVA] = 0xc3;
  Text.Data[SecondTargetVA - EntryVA] = 0xc3;
  Img.Segments.push_back(std::move(Text));

  Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = EntryVA;
  TextSection.Size = 0x140;
  TextSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(TextSection));
  Img.KnownCodeRanges.emplace_back(EntryVA, EntryVA + Body.size());
  Img.KnownCodeRanges.emplace_back(OwnerVA, OwnerVA + 0x40);

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  CFGBuilder Builder;
  const std::set<va_t> FunctionEntries{EntryVA, OwnerVA};
  Builder.setKnownFuncEntries(&FunctionEntries);
  const LowFunc Function = Builder.build(Img, Dec, EntryVA, "two_returns");

  const auto Evidence = pipeline_detail::collectReturnedCodeEvidenceForTesting(
      Img, {Function}, {FirstTargetVA, SecondTargetVA});
  ASSERT_TRUE(Evidence.AnalysisComplete);
  ASSERT_EQ(Evidence.OccurrencesByFunction.size(), 1u);
  const auto &Occurrences = Evidence.OccurrencesByFunction.front();
  ASSERT_EQ(Occurrences.size(), 2u);
  EXPECT_LT(std::tie(Occurrences[0].ReturnAddr, Occurrences[0].ReturnSeq),
            std::tie(Occurrences[1].ReturnAddr, Occurrences[1].ReturnSeq));
  EXPECT_TRUE(Occurrences[0].Complete);
  EXPECT_TRUE(Occurrences[1].Complete);
  EXPECT_EQ(Occurrences[0].Targets, (std::vector<va_t>{FirstTargetVA}));
  EXPECT_EQ(Occurrences[1].Targets, (std::vector<va_t>{SecondTargetVA}));
  EXPECT_EQ(Evidence.TargetsByFunction.front(),
            (std::set<va_t>{FirstTargetVA, SecondTargetVA}));
}

TEST(CFGBuilderCoverage,
     KeepsMergedReturnedCodeTargetsCompleteButNotUniquelyAuthorized) {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t OwnerVA = EntryVA + 0x100;
  constexpr va_t FirstTargetVA = OwnerVA + 0x10;
  constexpr va_t SecondTargetVA = OwnerVA + 0x20;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = EntryVA;

  Segment Text;
  Text.Name = ".text";
  Text.VA = EntryVA;
  Text.Size = 0x140;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  const std::vector<uint8_t> Body{
      0x85, 0xc9,                               // test ecx,ecx
      0x74, 0x09,                               // je second
      0x48, 0x8d, 0x05, 0x05, 0x01, 0x00, 0x00, // lea rax,FirstTargetVA
      0xeb, 0x07,                               // jmp joined_return
      0x48, 0x8d, 0x05, 0x0c, 0x01, 0x00, 0x00, // lea rax,SecondTargetVA
      0xc3};                                    // joined_return: ret
  std::copy(Body.begin(), Body.end(), Text.Data.begin());
  Text.Data[FirstTargetVA - EntryVA] = 0xc3;
  Text.Data[SecondTargetVA - EntryVA] = 0xc3;
  Img.Segments.push_back(std::move(Text));

  Section SourceSection;
  SourceSection.Name = ".text$catch";
  SourceSection.VA = EntryVA;
  SourceSection.Size = Body.size();
  SourceSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(SourceSection));
  Section FirstTargetSection;
  FirstTargetSection.Name = ".text$first";
  FirstTargetSection.VA = OwnerVA;
  FirstTargetSection.Size = 0x20;
  FirstTargetSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(FirstTargetSection));
  Section SecondTargetSection;
  SecondTargetSection.Name = ".text$second";
  SecondTargetSection.VA = SecondTargetVA;
  SecondTargetSection.Size = 0x20;
  SecondTargetSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(SecondTargetSection));
  Img.KnownCodeRanges.emplace_back(EntryVA, EntryVA + Body.size());
  Img.KnownCodeRanges.emplace_back(OwnerVA, OwnerVA + 0x40);

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  CFGBuilder Builder;
  const std::set<va_t> FunctionEntries{EntryVA, OwnerVA};
  Builder.setKnownFuncEntries(&FunctionEntries);
  const LowFunc Function = Builder.build(Img, Dec, EntryVA, "merged_return");

  const auto Evidence = pipeline_detail::collectReturnedCodeEvidenceForTesting(
      Img, {Function}, {FirstTargetVA, SecondTargetVA});
  ASSERT_TRUE(Evidence.AnalysisComplete);
  ASSERT_EQ(Evidence.OccurrencesByFunction.size(), 1u);
  ASSERT_EQ(Evidence.OccurrencesByFunction.front().size(), 1u);
  const LowCxxContinuationExitEvidence &Occurrence =
      Evidence.OccurrencesByFunction.front().front();
  EXPECT_TRUE(Occurrence.Complete);
  EXPECT_EQ(Occurrence.Targets,
            (std::vector<va_t>{FirstTargetVA, SecondTargetVA}));
  EXPECT_FALSE(Occurrence.uniqueTarget().has_value());
  EXPECT_EQ(Evidence.TargetsByFunction.front(),
            (std::set<va_t>{FirstTargetVA, SecondTargetVA}));

  const auto MissingCandidate =
      pipeline_detail::collectReturnedCodeEvidenceForTesting(Img, {Function},
                                                             {FirstTargetVA});
  ASSERT_TRUE(MissingCandidate.AnalysisComplete);
  ASSERT_EQ(MissingCandidate.CompleteByFunction.size(), 1u);
  EXPECT_FALSE(MissingCandidate.CompleteByFunction.front());
  EXPECT_TRUE(MissingCandidate.TargetsByFunction.front().empty());
  ASSERT_EQ(MissingCandidate.OccurrencesByFunction.size(), 1u);
  ASSERT_EQ(MissingCandidate.OccurrencesByFunction.front().size(), 1u);
  EXPECT_FALSE(MissingCandidate.OccurrencesByFunction.front().front().Complete);
  EXPECT_TRUE(
      MissingCandidate.OccurrencesByFunction.front().front().Targets.empty());
}

TEST(CFGBuilderCoverage,
     MarksReturnedCodeOccurrenceIncompleteWhenOnePathIsUnauthenticated) {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t OwnerVA = EntryVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x10;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = EntryVA;

  Segment Text;
  Text.Name = ".text";
  Text.VA = EntryVA;
  Text.Size = 0x140;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  const std::vector<uint8_t> Body{0x85, 0xc9, // test ecx,ecx
                                  0x74, 0x09, // je scalar_path
                                  0x48, 0x8d, 0x05, 0x05,
                                  0x01, 0x00, 0x00, // lea rax,TargetVA
                                  0xeb, 0x02,       // jmp joined_return
                                  0x31, 0xc0,       // scalar_path: xor eax,eax
                                  0xc3};            // joined_return: ret
  std::copy(Body.begin(), Body.end(), Text.Data.begin());
  Text.Data[TargetVA - EntryVA] = 0xc3;
  Img.Segments.push_back(std::move(Text));

  Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = EntryVA;
  TextSection.Size = 0x140;
  TextSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(TextSection));
  Img.KnownCodeRanges.emplace_back(EntryVA, EntryVA + Body.size());
  Img.KnownCodeRanges.emplace_back(OwnerVA, OwnerVA + 0x40);

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  CFGBuilder Builder;
  const std::set<va_t> FunctionEntries{EntryVA, OwnerVA};
  Builder.setKnownFuncEntries(&FunctionEntries);
  const LowFunc Function =
      Builder.build(Img, Dec, EntryVA, "incomplete_return");

  const auto Evidence = pipeline_detail::collectReturnedCodeEvidenceForTesting(
      Img, {Function}, {TargetVA});
  ASSERT_TRUE(Evidence.AnalysisComplete);
  ASSERT_EQ(Evidence.CompleteByFunction.size(), 1u);
  EXPECT_FALSE(Evidence.CompleteByFunction.front());
  EXPECT_TRUE(Evidence.TargetsByFunction.front().empty());
  ASSERT_EQ(Evidence.OccurrencesByFunction.size(), 1u);
  ASSERT_EQ(Evidence.OccurrencesByFunction.front().size(), 1u);
  const LowCxxContinuationExitEvidence &Occurrence =
      Evidence.OccurrencesByFunction.front().front();
  EXPECT_FALSE(Occurrence.Complete);
  EXPECT_TRUE(Occurrence.Targets.empty());
  EXPECT_FALSE(Occurrence.uniqueTarget().has_value());
}

TEST(CFGBuilderCoverage,
     DoesNotExposePartialReturnedCodeEvidenceAfterBudgetFailure) {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t OwnerVA = EntryVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x10;

  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = EntryVA;

  Segment Text;
  Text.Name = ".text";
  Text.VA = EntryVA;
  Text.Size = 0x120;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xcc);
  const std::vector<uint8_t> Body{0x48, 0x8d, 0x05, 0x09,
                                  0x01, 0x00, 0x00, // lea rax,TargetVA
                                  0xc3};            // ret
  std::copy(Body.begin(), Body.end(), Text.Data.begin());
  Text.Data[TargetVA - EntryVA] = 0xc3;
  Img.Segments.push_back(std::move(Text));

  Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = EntryVA;
  TextSection.Size = 0x120;
  TextSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(TextSection));
  Img.KnownCodeRanges.emplace_back(EntryVA, EntryVA + Body.size());
  Img.KnownCodeRanges.emplace_back(OwnerVA, OwnerVA + 0x20);

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  CFGBuilder Builder;
  const std::set<va_t> FunctionEntries{EntryVA, OwnerVA};
  Builder.setKnownFuncEntries(&FunctionEntries);
  const LowFunc Function = Builder.build(Img, Dec, EntryVA, "budget_return");

  const auto Evidence = pipeline_detail::collectReturnedCodeEvidenceForTesting(
      Img, {Function}, {TargetVA}, 0);
  EXPECT_FALSE(Evidence.AnalysisComplete);
  EXPECT_TRUE(Evidence.TargetsByFunction.empty());
  EXPECT_TRUE(Evidence.CompleteByFunction.empty());
  EXPECT_TRUE(Evidence.OccurrencesByFunction.empty());
}

TEST(CFGBuilderCoverage, BindsContinuationExitToRenumberedMedReturnOccurrence) {
  const LowFunc Low = continuationBindingLowFunc();
  const MedFunc Med =
      LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF);

  ASSERT_TRUE(Med.CxxContinuationExitAnalysisComplete);
  ASSERT_EQ(Med.CxxContinuationExits.size(), 1u);
  const MedCxxContinuationExitEvidence &Exit = Med.CxxContinuationExits.front();
  EXPECT_EQ(Exit.BlockId, 1);
  EXPECT_EQ(Exit.ReturnAddr, Low.CxxContinuationExits.front().ReturnAddr);
  EXPECT_EQ(Exit.ReturnSeq, Low.CxxContinuationExits.front().ReturnSeq);
  EXPECT_EQ(Exit.Targets, Low.CxxContinuationExits.front().Targets);
  EXPECT_TRUE(Exit.Complete);
  EXPECT_EQ(Exit.uniqueTarget(),
            Low.CxxContinuationExits.front().uniqueTarget());

  const MedBlock *BoundBlock = nullptr;
  const MedOp *BoundReturn = nullptr;
  for (const MedBlock &Block : Med.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Block.Id == Exit.BlockId && Op.Opcode == NdOp::RETURN &&
          Op.Addr == Exit.ReturnAddr && Op.OriginSeq == Exit.ReturnSeq) {
        BoundBlock = &Block;
        BoundReturn = &Op;
      }
  ASSERT_NE(BoundBlock, nullptr);
  ASSERT_NE(BoundReturn, nullptr);
  ASSERT_EQ(BoundReturn->NumInputs, 1u);
  EXPECT_EQ(Exit.ReturnValue, BoundReturn->Inputs[0]);
}

TEST(CFGBuilderCoverage,
     RejectsEntireContinuationExitPlanOnAmbiguousOrInvalidMedBinding) {
  LowFunc Ambiguous = continuationBindingLowFunc();
  LowBlock Duplicate = Ambiguous.Blocks.back();
  Duplicate.Id = 3;
  Duplicate.StartAddr += 0x10;
  Duplicate.EndAddr += 0x10;
  Duplicate.Preds.clear();
  Ambiguous.Blocks.push_back(std::move(Duplicate));
  const MedFunc AmbiguousMed =
      LowToMedConverter().convert(Ambiguous, Arch::X64, BinaryFormat::COFF);
  EXPECT_FALSE(AmbiguousMed.CxxContinuationExitAnalysisComplete);
  EXPECT_TRUE(AmbiguousMed.CxxContinuationExits.empty());

  LowFunc InvalidWidth = continuationBindingLowFunc();
  LowBlock NarrowReturn;
  NarrowReturn.Id = 3;
  NarrowReturn.StartAddr = InvalidWidth.Entry + 0x30;
  NarrowReturn.EndAddr = NarrowReturn.StartAddr + 1;
  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = NarrowReturn.StartAddr;
  Return.Seq = 10;
  Return.addInput(NdVar::reg(x86reg::RAX, 4));
  NarrowReturn.Ops.push_back(std::move(Return));
  InvalidWidth.Blocks.push_back(std::move(NarrowReturn));
  LowCxxContinuationExitEvidence NarrowEvidence;
  NarrowEvidence.ReturnAddr = InvalidWidth.Entry + 0x30;
  NarrowEvidence.ReturnSeq = 10;
  NarrowEvidence.Targets = {InvalidWidth.Entry + 0x110};
  NarrowEvidence.Complete = true;
  InvalidWidth.CxxContinuationExits.push_back(std::move(NarrowEvidence));
  const MedFunc InvalidWidthMed =
      LowToMedConverter().convert(InvalidWidth, Arch::X64, BinaryFormat::COFF);
  EXPECT_FALSE(InvalidWidthMed.CxxContinuationExitAnalysisComplete);
  EXPECT_TRUE(InvalidWidthMed.CxxContinuationExits.empty());

  LowFunc Missing = continuationBindingLowFunc();
  Missing.CxxContinuationExits.front().ReturnSeq = 999;
  const MedFunc MissingMed =
      LowToMedConverter().convert(Missing, Arch::X64, BinaryFormat::COFF);
  EXPECT_FALSE(MissingMed.CxxContinuationExitAnalysisComplete);
  EXPECT_TRUE(MissingMed.CxxContinuationExits.empty());

  LowFunc InvalidTarget = continuationBindingLowFunc();
  InvalidTarget.CxxContinuationExits.front().Targets = {InvalidVA};
  const MedFunc InvalidTargetMed =
      LowToMedConverter().convert(InvalidTarget, Arch::X64, BinaryFormat::COFF);
  EXPECT_FALSE(InvalidTargetMed.CxxContinuationExitAnalysisComplete);
  EXPECT_TRUE(InvalidTargetMed.CxxContinuationExits.empty());
}

TEST(CFGBuilderCoverage, AnFH4CatchWithNoDataOfItsOwnReturnsAContinuation) {
  // MSVC /Od gives a catch block that handles no exception itself no
  // handler data, so no FuncInfo of its own says that it is a catch funclet:
  // the owner's try names it, and it returns where the owner continues
  // (`lea rax, cont; ret`). That address begins a block of the owner, or the
  // C has nowhere to resume the owner after the catch. A funclet no try
  // names is no catch, and what it returns says nothing.
  constexpr va_t CatchVA = 0x140001000;
  constexpr va_t OwnerVA = CatchVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;
  for (const bool Named : {true, false}) {
    SCOPED_TRACE(Named);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.DumpLow = true;
    Options.EmitDumpOutput = false;
    const PipelineResult Result = Pipeline().run(
        continuationPipelineImage(true, /*DataLessFH4=*/true, Named), Context,
        Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Owner = std::find_if(
        Result.LowFuncs.begin(), Result.LowFuncs.end(),
        [&](const LowFunc &Function) { return Function.Entry == OwnerVA; });
    ASSERT_NE(Owner, Result.LowFuncs.end());
    EXPECT_EQ(std::any_of(Owner->Blocks.begin(), Owner->Blocks.end(),
                          [&](const LowBlock &Block) {
                            return Block.StartAddr == TargetVA;
                          }),
              Named);
  }
}

TEST(CFGBuilderCoverage,
     PublishesContinuationExitSnapshotOnlyAfterStablePipelineClosure) {
  constexpr va_t CatchVA = 0x140001000;
  constexpr va_t OwnerVA = CatchVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;

  auto Run = [](BinaryImage Img, std::optional<size_t> Budget) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.DumpLow = true;
    Options.EmitDumpOutput = false;
    Options.EHContinuationEvidenceBudgetForTesting = Budget;
    return Pipeline().run(Img, Context, Options);
  };
  auto FindLow = [](const PipelineResult &Result, va_t Entry) {
    return std::find_if(
        Result.LowFuncs.begin(), Result.LowFuncs.end(),
        [&](const LowFunc &Function) { return Function.Entry == Entry; });
  };
  auto FindMed = [](const PipelineResult &Result, va_t Entry) {
    return std::find_if(
        Result.MedFuncs.begin(), Result.MedFuncs.end(),
        [&](const MedFunc &Function) { return Function.Entry == Entry; });
  };
  auto HasBlockAt = [](const LowFunc &Function, va_t Address) {
    return std::any_of(
        Function.Blocks.begin(), Function.Blocks.end(),
        [&](const LowBlock &Block) { return Block.StartAddr == Address; });
  };

  const PipelineResult Stable = Run(continuationPipelineImage(), std::nullopt);
  ASSERT_TRUE(Stable.Success) << Stable.Error;
  const auto StableCatch = FindLow(Stable, CatchVA);
  const auto StableOwner = FindLow(Stable, OwnerVA);
  ASSERT_NE(StableCatch, Stable.LowFuncs.end());
  ASSERT_NE(StableOwner, Stable.LowFuncs.end());
  ASSERT_TRUE(StableCatch->CxxContinuationExitAnalysisComplete);
  ASSERT_EQ(StableCatch->CxxContinuationExits.size(), 1u);
  EXPECT_EQ(StableCatch->CxxContinuationExits.front().uniqueTarget(),
            std::optional<va_t>(TargetVA));
  EXPECT_TRUE(HasBlockAt(*StableOwner, TargetVA));

  const auto StableMedCatch = FindMed(Stable, CatchVA);
  ASSERT_NE(StableMedCatch, Stable.MedFuncs.end());
  EXPECT_TRUE(StableMedCatch->CxxContinuationExitAnalysisComplete);
  ASSERT_EQ(StableMedCatch->CxxContinuationExits.size(), 1u);
  EXPECT_EQ(StableMedCatch->CxxContinuationExits.front().uniqueTarget(),
            std::optional<va_t>(TargetVA));

  const PipelineResult ExactEmpty =
      Run(continuationPipelineImage(false), std::nullopt);
  ASSERT_TRUE(ExactEmpty.Success) << ExactEmpty.Error;
  const auto ExactEmptyCatch = FindLow(ExactEmpty, CatchVA);
  ASSERT_NE(ExactEmptyCatch, ExactEmpty.LowFuncs.end());
  ASSERT_TRUE(ExactEmptyCatch->CxxContinuationExitAnalysisComplete);
  ASSERT_EQ(ExactEmptyCatch->CxxContinuationExits.size(), 1u);
  EXPECT_TRUE(ExactEmptyCatch->CxxContinuationExits.front().Complete);
  EXPECT_TRUE(ExactEmptyCatch->CxxContinuationExits.front().Targets.empty());
  EXPECT_FALSE(
      ExactEmptyCatch->CxxContinuationExits.front().uniqueTarget().has_value());
  const auto ExactEmptyMedCatch = FindMed(ExactEmpty, CatchVA);
  ASSERT_NE(ExactEmptyMedCatch, ExactEmpty.MedFuncs.end());
  EXPECT_TRUE(ExactEmptyMedCatch->CxxContinuationExitAnalysisComplete);
  ASSERT_EQ(ExactEmptyMedCatch->CxxContinuationExits.size(), 1u);
  EXPECT_TRUE(ExactEmptyMedCatch->CxxContinuationExits.front().Complete);
  EXPECT_TRUE(ExactEmptyMedCatch->CxxContinuationExits.front().Targets.empty());

  const PipelineResult Exhausted = Run(continuationPipelineImage(), 0);
  ASSERT_TRUE(Exhausted.Success) << Exhausted.Error;
  const auto ExhaustedCatch = FindLow(Exhausted, CatchVA);
  const auto ExhaustedOwner = FindLow(Exhausted, OwnerVA);
  ASSERT_NE(ExhaustedCatch, Exhausted.LowFuncs.end());
  ASSERT_NE(ExhaustedOwner, Exhausted.LowFuncs.end());
  EXPECT_FALSE(ExhaustedCatch->CxxContinuationExitAnalysisComplete);
  EXPECT_TRUE(ExhaustedCatch->CxxContinuationExits.empty());
  EXPECT_FALSE(HasBlockAt(*ExhaustedOwner, TargetVA));
  EXPECT_TRUE(
      std::none_of(Exhausted.LowFuncs.begin(), Exhausted.LowFuncs.end(),
                   [](const LowFunc &Function) {
                     return Function.CxxContinuationExitAnalysisComplete ||
                            !Function.CxxContinuationExits.empty();
                   }));
}

TEST(CFGBuilderCoverage, ConditionalTailCallsKeepOtherCatchContinuations) {
  // A conditional jump to another function's entry becomes a block CFG
  // recovery adds, a call and a RETURN that no instruction owns, so no exit
  // record can name it.  That leaves its own function's returned code
  // incomplete, not the catch funclet's: the funclet's continuation stays a
  // root of the parent.
  constexpr va_t CatchVA = 0x140001000;
  constexpr va_t OwnerVA = CatchVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;
  constexpr va_t TailVA = CatchVA + 0x40;
  constexpr va_t CalleeVA = CatchVA + 0x60;
  BinaryImage Img = continuationPipelineImage();
  Segment &Text = Img.Segments.front();
  const std::vector<uint8_t> Tail = {0x85, 0xc9,              // test ecx, ecx
                                     0x0f, 0x84, 0x18,        // jz Callee
                                     0x00, 0x00, 0x00, 0xc3}; // ret
  std::copy(Tail.begin(), Tail.end(), Text.Data.begin() + (TailVA - Text.VA));
  Text.Data[CalleeVA - Text.VA] = 0xc3; // ret
  ASSERT_EQ(TailVA + 8 + 0x18, CalleeVA);
  Img.KnownCodeRanges.emplace_back(TailVA, TailVA + Tail.size());
  Img.KnownCodeRanges.emplace_back(CalleeVA, CalleeVA + 1);
  Img.Symbols.push_back(Symbol::makeFunc(TailVA, Tail.size()));
  Img.Symbols.push_back(Symbol::makeFunc(CalleeVA, 1));

  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.DumpLow = true;
  Options.EmitDumpOutput = false;
  const PipelineResult Result = Pipeline().run(Img, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  const auto FindLow = [&](va_t Entry) {
    return std::find_if(
        Result.LowFuncs.begin(), Result.LowFuncs.end(),
        [&](const LowFunc &Function) { return Function.Entry == Entry; });
  };
  const auto Jumping = FindLow(TailVA);
  ASSERT_NE(Jumping, Result.LowFuncs.end());
  // The conditional tail call's RETURN is the one no instruction owns.
  EXPECT_TRUE(std::any_of(Jumping->Blocks.begin(), Jumping->Blocks.end(),
                          [](const LowBlock &Block) {
                            return std::any_of(
                                Block.Ops.begin(), Block.Ops.end(),
                                [](const LowOp &Op) {
                                  return Op.Opcode == NdOp::RETURN &&
                                         (Op.Addr == InvalidVA || Op.Seq < 0);
                                });
                          }));
  const auto Catch = FindLow(CatchVA);
  const auto Owner = FindLow(OwnerVA);
  ASSERT_NE(Catch, Result.LowFuncs.end());
  ASSERT_NE(Owner, Result.LowFuncs.end());
  ASSERT_TRUE(Catch->CxxContinuationExitAnalysisComplete);
  ASSERT_EQ(Catch->CxxContinuationExits.size(), 1u);
  EXPECT_EQ(Catch->CxxContinuationExits.front().uniqueTarget(),
            std::optional<va_t>(TargetVA));
  EXPECT_TRUE(std::any_of(
      Owner->Blocks.begin(), Owner->Blocks.end(),
      [&](const LowBlock &Block) { return Block.StartAddr == TargetVA; }));
}

TEST(CFGBuilderCoverage, FH4CatchFuncletsWithoutContinuationsReturnOne) {
  // An FH4 handler that records no continuation address continues where its
  // catch funclet returns, as every FH3 handler does; one that records an
  // address continues there, whatever the funclet returns.
  constexpr va_t CatchVA = 0x140001000;
  constexpr va_t OwnerVA = CatchVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;
  for (bool Recorded : {false, true}) {
    SCOPED_TRACE(Recorded ? "recorded continuation" : "returned continuation");
    BinaryImage Img = continuationPipelineImage();
    for (ExceptionFunction &Function : Img.ExceptionMetadata.Functions) {
      Function.Personality = ExceptionPersonality::CxxFrameHandler4;
      Function.Cxx->NativeEncoding = CxxExceptionInfo::Encoding::FH4;
      // FH4 gives a catch funclet a FuncInfo of its own, which says that
      // it is one, and separates neither.
      Function.Cxx->IsSeparated = false;
    }
    ExceptionFunction &Catch = Img.ExceptionMetadata.Functions.front();
    ASSERT_EQ(Catch.CodeRange.Begin, CatchVA);
    Catch.Cxx->NativeFuncInfoVA += 0x100;
    ExceptionFunction &Owner = Img.ExceptionMetadata.Functions.back();
    ASSERT_EQ(Owner.CodeRange.Begin, OwnerVA);
    if (Recorded)
      Owner.Cxx->TryBlocks.front().Handlers.front().ContinuationVAs = {OwnerVA +
                                                                       0x30};

    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.DumpLow = true;
    Options.EmitDumpOutput = false;
    const PipelineResult Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Parent = std::find_if(
        Result.LowFuncs.begin(), Result.LowFuncs.end(),
        [&](const LowFunc &Function) { return Function.Entry == OwnerVA; });
    ASSERT_NE(Parent, Result.LowFuncs.end());
    EXPECT_EQ(std::any_of(Parent->Blocks.begin(), Parent->Blocks.end(),
                          [&](const LowBlock &Block) {
                            return Block.StartAddr == TargetVA;
                          }),
              !Recorded);
    // The continuation enters its parent's frame from the funclet, which
    // the frame proof binds; a root alone would read that frame as the
    // parent's incoming arguments.
    EXPECT_EQ(std::any_of(Parent->CxxContinuationEntries.begin(),
                          Parent->CxxContinuationEntries.end(),
                          [&](const LowCxxContinuationEntryEvidence &Entry) {
                            return Entry.Target == TargetVA &&
                                   Entry.SourceEntry == CatchVA;
                          }),
              !Recorded);
  }
}

TEST(CFGBuilderCoverage, FH4ContinuationRootsAreReadOncePerImage) {
  // The catch continuation an FH4 handler names in another function of its
  // record is that function's root.  A selected run that shares the
  // analysis cache reads such continuations from the cache's inventory, once
  // for every run.
  constexpr va_t CatchVA = 0x140001000;
  constexpr va_t OwnerVA = CatchVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;
  BinaryImage Img = continuationPipelineImage(/*ReturnAddress=*/false);
  for (ExceptionFunction &Function : Img.ExceptionMetadata.Functions)
    Function.Cxx->NativeEncoding = CxxExceptionInfo::Encoding::FH4;
  ExceptionFunction &Catch = Img.ExceptionMetadata.Functions.front();
  ASSERT_EQ(Catch.CodeRange.Begin, CatchVA);
  CxxCatchHandler Handler;
  Handler.HandlerVA = CatchVA;
  Handler.ContinuationVAs = {TargetVA};
  CxxTryBlock Try;
  Try.Handlers.push_back(std::move(Handler));
  Catch.Cxx->TryBlocks.push_back(std::move(Try));

  EXPECT_EQ(pipeline_detail::fh4ContinuationCandidates(Img),
            (std::vector<std::pair<va_t, va_t>>{{OwnerVA, TargetVA}}));
  const auto Roots =
      pipeline_detail::collectWindowsEHContinuationRootsForTesting(
          Img, {}, {OwnerVA}, std::nullopt, /*CompleteModule=*/false);
  EXPECT_EQ(Roots.RootsByOwner,
            (std::map<va_t, std::set<va_t>>{{OwnerVA, {TargetVA}}}));

  PipelineAnalysisCache Cache;
  for (int Run = 0; Run < 2; ++Run) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.DumpLow = true;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {OwnerVA};
    Options.AnalysisCache = &Cache;
    const PipelineResult Result = Pipeline().run(Img, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    const auto Owner = std::find_if(
        Result.LowFuncs.begin(), Result.LowFuncs.end(),
        [&](const LowFunc &Function) { return Function.Entry == OwnerVA; });
    ASSERT_NE(Owner, Result.LowFuncs.end()) << "run " << Run;
    EXPECT_TRUE(std::any_of(
        Owner->Blocks.begin(), Owner->Blocks.end(),
        [&](const LowBlock &Block) { return Block.StartAddr == TargetVA; }))
        << "run " << Run;
  }
}

TEST(CFGBuilderCoverage, AnImageWithoutTheLocalUnwindRoutineNeedsNoInventory) {
  // Only a call to the local-unwind routine names a local-unwind
  // continuation. An image without such a call has no such evidence, so its
  // discovery completes without an inventory, even with no budget.
  constexpr va_t SourceVA = 0x140001000;
  constexpr va_t OwnerVA = SourceVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;
  BinaryImage Img = continuationPipelineImage();
  Img.ExceptionMetadata.Functions.front().Cxx->IsCatchFunclet = false;
  const std::set<va_t> Entries{SourceVA, OwnerVA};
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  CFGBuilder Builder;
  Builder.setKnownFuncEntries(&Entries);
  const std::vector<LowFunc> Bodies{Builder.build(Img, Dec, SourceVA, "source"),
                                    Builder.build(Img, Dec, OwnerVA, "owner")};
  ASSERT_EQ(Bodies.front().CodeRefTargets, (std::vector<va_t>{TargetVA}));
  const auto Roots =
      pipeline_detail::collectWindowsEHContinuationRootsForTesting(
          Img, Bodies, Entries, size_t{0});
  EXPECT_TRUE(Roots.AnalysisComplete);
  EXPECT_TRUE(Roots.RootsByOwner.empty());
  EXPECT_TRUE(Roots.LocalUnwindsByOwner.empty());

  // An import that nothing calls names no continuation either.
  Import LocalUnwind;
  LocalUnwind.Name = "_local_unwind";
  LocalUnwind.Module = "VCRUNTIME140.dll";
  Img.Imports.push_back(LocalUnwind);
  EXPECT_TRUE(pipeline_detail::collectWindowsEHContinuationRootsForTesting(
                  Img, Bodies, Entries, size_t{0})
                  .AnalysisComplete);
}

TEST(CFGBuilderCoverage, ACatchThatUsesX87StillReturnsItsContinuation) {
  // A function that uses the x87 stack hands its state over just before it
  // returns. That writes no register, so the returned address stays exact.
  constexpr va_t CatchVA = 0x140001000;
  constexpr va_t OwnerVA = CatchVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;
  BinaryImage Img = continuationPipelineImage();
  const std::vector<uint8_t> Body{0xd9, 0xe8,              // fld1
                                  0xdd, 0xd8,              // fstp st(0)
                                  0x48, 0x8d, 0x05, 0x15,  // lea rax,TargetVA
                                  0x01, 0x00, 0x00, 0xc3}; // ret
  std::copy(Body.begin(), Body.end(), Img.Segments.front().Data.begin());
  Img.KnownCodeRanges.front().second = CatchVA + Body.size();
  Img.Symbols.front().Size = Body.size();
  Img.ExceptionMetadata.Functions.front().CodeRange.End = CatchVA + Body.size();
  const std::set<va_t> Entries{CatchVA, OwnerVA};
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  Dec.configureFor(Img);
  CFGBuilder Builder;
  Builder.setKnownFuncEntries(&Entries);
  const std::vector<LowFunc> Bodies{Builder.build(Img, Dec, CatchVA, "catch"),
                                    Builder.build(Img, Dec, OwnerVA, "owner")};
  ASSERT_TRUE(handsX87StateOver(Bodies.front(), CatchVA + 11));
  const auto Roots =
      pipeline_detail::collectWindowsEHContinuationRootsForTesting(Img, Bodies,
                                                                   Entries);
  EXPECT_TRUE(Roots.AnalysisComplete);
  EXPECT_EQ(Roots.RootsByOwner,
            (std::map<va_t, std::set<va_t>>{{OwnerVA, {TargetVA}}}));
}

TEST(CFGBuilderCoverage, AnUnreadUnwindTargetWithholdsNoOtherContinuation) {
  // One function computes the address it unwinds to, or names more addresses
  // than the inventory may record. Its own target stays unknown; the
  // continuation of a catch elsewhere does not depend on it.
  constexpr va_t CatchVA = 0x140001000;
  constexpr va_t OwnerVA = CatchVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;
  constexpr va_t UnwinderVA = CatchVA + 0x40, StubVA = CatchVA + 0xf0;
  for (const bool Computed : {true, false}) {
    SCOPED_TRACE(Computed);
    BinaryImage Img = continuationPipelineImage();
    std::vector<uint8_t> Body;
    const auto CallStub = [&] {
      const auto Rel = static_cast<uint32_t>(StubVA - UnwinderVA) -
                       static_cast<uint32_t>(Body.size() + 5);
      Body.insert(Body.end(), {0xe8, static_cast<uint8_t>(Rel), 0, 0, 0});
    };
    if (Computed) {
      Body = {0x48, 0x8b, 0x12}; // mov rdx,[rdx]
      CallStub();
    } else {
      for (int I = 0; I != 12; ++I) {
        Body.insert(Body.end(), {0x48, 0x8d, 0x15, 0, 0, 0, 0}); // lea rdx,next
        CallStub();
      }
    }
    Body.push_back(0xc3);
    ASSERT_LE(UnwinderVA + Body.size(), StubVA);
    Segment &Text = Img.Segments.front();
    std::copy(Body.begin(), Body.end(),
              Text.Data.begin() + (UnwinderVA - Text.VA));
    Text.Data[StubVA - Text.VA] = 0xc3;
    Img.KnownCodeRanges.emplace_back(UnwinderVA, UnwinderVA + Body.size());
    Img.Symbols.push_back(Symbol::makeFunc(UnwinderVA, Body.size()));
    Import LocalUnwind;
    LocalUnwind.Name = "_local_unwind";
    LocalUnwind.Module = "VCRUNTIME140.dll";
    Img.Imports.push_back(LocalUnwind);
    ASSERT_TRUE(Img.recordImportStub(StubVA, 0));
    const std::set<va_t> Entries{CatchVA, UnwinderVA, StubVA, OwnerVA};
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::X64));
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    const std::vector<LowFunc> Bodies{
        Builder.build(Img, Dec, CatchVA, "catch"),
        Builder.build(Img, Dec, OwnerVA, "owner"),
        Builder.build(Img, Dec, UnwinderVA, "unwinder")};
    const auto Roots =
        pipeline_detail::collectWindowsEHContinuationRootsForTesting(
            Img, Bodies, Entries,
            Computed ? std::nullopt : std::optional<size_t>{8});
    EXPECT_TRUE(Roots.AnalysisComplete);
    EXPECT_EQ(Roots.RootsByOwner,
              (std::map<va_t, std::set<va_t>>{{OwnerVA, {TargetVA}}}));
    EXPECT_TRUE(Roots.LocalUnwindsByOwner.empty());
  }
}

TEST(CFGBuilderCoverage, ACatchReturnIsReadFromTheFuncletsAlone) {
  // Only a catch funclet's returned value is read, and no function's address
  // solve reads another's, so a body elsewhere that would spend the
  // inventory's budget leaves the funclet's continuation complete.
  constexpr va_t CatchVA = 0x140001000;
  constexpr va_t OwnerVA = CatchVA + 0x100;
  constexpr va_t TargetVA = OwnerVA + 0x20;
  constexpr va_t ChainVA = CatchVA + 0x40;
  BinaryImage Img = continuationPipelineImage();
  Segment &Text = Img.Segments.front();
  std::vector<uint8_t> Chain;
  for (int I = 0; I != 15; ++I)
    Chain.insert(Chain.end(), {0x85, 0xc9, 0x74, 0x00}); // test ecx,ecx; je +0
  Chain.push_back(0xc3);
  std::copy(Chain.begin(), Chain.end(),
            Text.Data.begin() + (ChainVA - Text.VA));
  Img.KnownCodeRanges.emplace_back(ChainVA, ChainVA + Chain.size());
  Img.Symbols.push_back(Symbol::makeFunc(ChainVA, Chain.size()));
  const std::set<va_t> Entries{CatchVA, ChainVA, OwnerVA};
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  CFGBuilder Builder;
  Builder.setKnownFuncEntries(&Entries);
  const std::vector<LowFunc> Bodies{Builder.build(Img, Dec, CatchVA, "catch"),
                                    Builder.build(Img, Dec, OwnerVA, "owner"),
                                    Builder.build(Img, Dec, ChainVA, "chain")};
  ASSERT_GE(Bodies.back().Blocks.size(), 15u);
  const auto Roots =
      pipeline_detail::collectWindowsEHContinuationRootsForTesting(
          Img, Bodies, Entries, size_t{8});
  ASSERT_TRUE(Roots.AnalysisComplete);
  EXPECT_EQ(Roots.RootsByOwner,
            (std::map<va_t, std::set<va_t>>{{OwnerVA, {TargetVA}}}));
}

TEST(CFGBuilderCoverage, LocalUnwindTargetRequiresExclusiveSameFrameUses) {
  constexpr va_t Entry = 0x140001000, Target = Entry + 0x20;
  constexpr va_t Stub = Entry + 0x180;
  auto Make = [&]() {
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = 0x140000000;
    Img.Entry = Entry;
    Segment Text;
    Text.Name = ".text";
    Text.VA = Entry;
    Text.Size = 0x181;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0xcc);
    const uint8_t Prologue[] = {
        0x48, 0x83, 0xec, 0x28,             // sub rsp,40
        0x48, 0x89, 0x64, 0x24, 0x20,       // mov [rsp+32],rsp
        0x48, 0x8d, 0x15, 0x10, 0,    0, 0, // lea rdx,Target
        0x48, 0x8b, 0x4c, 0x24, 0x20,       // mov rcx,[rsp+32]
        0xe8, 0x66, 0x01, 0,    0};         // call Stub
    std::copy(std::begin(Prologue), std::end(Prologue), Text.Data.begin());
    std::fill(Text.Data.begin() + 0x1a, Text.Data.begin() + 0x21, 0x90);
    Text.Data[0x21] = 0xeb;
    Text.Data[0x22] = 0x0d;
    const uint8_t Return[] = {0x48, 0x83, 0xc4, 0x28, 0xc3};
    std::copy(std::begin(Return), std::end(Return), Text.Data.begin() + 0x30);
    Text.Data[0x40] = 0xeb;
    Text.Data[0x41] = 0xee;
    Text.Data[0x180] = 0xc3;
    Img.Segments.push_back(std::move(Text));
    Img.Symbols.push_back(Symbol::makeFunc(Entry, 0x42));
    Import I;
    I.Name = "_local_unwind";
    I.Module = "VCRUNTIME140.dll";
    Img.Imports.push_back(I);
    EXPECT_TRUE(Img.recordImportStub(Stub, 0));
    ExceptionFunction EH;
    EH.CodeRange = {Entry, Entry + 0x42};
    EH.Encoding = ExceptionEncoding::X64UnwindV1;
    EH.UnwindVersion = 1;
    EH.UnwindFlags = 1;
    EH.PrologueSize = 4;
    EH.Personality = ExceptionPersonality::CSpecificHandler;
    UnwindOperation Alloc;
    Alloc.Kind = UnwindOperationKind::AllocateSmall;
    Alloc.CodeOffset = 4;
    Alloc.StackOffset = 40;
    EH.UnwindOperations.push_back(Alloc);
    EH.SEH.emplace();
    SEHScopeRecord Scope;
    Scope.GuardedRange = {Target, Target + 1};
    Scope.Kind = SEHScopeKind::CatchAll;
    Scope.HandlerVA = Entry + 0x40;
    EH.SEH->Scopes.push_back(Scope);
    Img.ExceptionMetadata.Functions.push_back(EH);
    Img.ExceptionMetadata.rebuildIndex();
    return Img;
  };
  for (unsigned Mutation = 0; Mutation != 17; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Img = Make();
    if (Mutation == 1)
      Img.Segments[0].Data[0x11] = 0x8d; // lea rcx,[rsp+32]: wrong frame
    if (Mutation == 16) {
      // The caller uses the x87 stack, so it hands its state over just before
      // the call. That keeps both arguments.
      const std::array<uint8_t, 4> UseX87{0xd9, 0xe8,  // fld1
                                          0xdd, 0xd8}; // fstp st(0)
      std::copy(UseX87.begin(), UseX87.end(),
                Img.Segments[0].Data.begin() + 0x1a);
    }
    if (Mutation == 2)
      Img.Imports[0].Name = "unknown_callback";
    if (Mutation == 10)
      Img.Imports[0].Module = "untrusted_runtime.dll";
    if (Mutation == 15) {
      // Only the runtime transfer reaches Target. An ordinary return from
      // this call would skip it and go directly to the epilogue.
      Img.Segments[0].Data[0x1a] = 0xeb;
      Img.Segments[0].Data[0x1b] = 0x14;
    }
    if (Mutation == 3) {
      Segment Data;
      Data.Name = ".data";
      Data.VA = Entry + 0x200;
      Data.Size = 8;
      Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      for (unsigned B = 0; B != 8; ++B)
        Data.Data.push_back(static_cast<uint8_t>(Target >> (B * 8)));
      Img.CodePtrRelocSlots.insert(Data.VA);
      Img.Segments.push_back(std::move(Data));
    }
    if (Mutation == 6 || Mutation == 8) {
      // Interpose either an opaque call or a partial overwrite between the
      // saved SP and its load. Neither may retain a must-value certificate.
      auto &Bytes = Img.Segments[0].Data;
      std::copy_backward(Bytes.begin() + 9, Bytes.begin() + 0x1a,
                         Bytes.begin() + 0x1f);
      const std::array<uint8_t, 5> OpaqueCall{0xe8, 0xf2, 0, 0, 0};
      const std::array<uint8_t, 5> PartialStore{0xc6, 0x44, 0x24, 0x20, 1};
      const auto &Insert = Mutation == 6 ? OpaqueCall : PartialStore;
      std::copy(Insert.begin(), Insert.end(), Bytes.begin() + 9);
      Bytes[0x11] = 0x0b; // adjusted lea rdx,Target
      Bytes[0x1b] = 0x61; // adjusted call Stub
      if (Mutation == 6) {
        Import Opaque;
        Opaque.Name = "opaque_function";
        Opaque.Module = "other.dll";
        Img.Imports.push_back(Opaque);
        ASSERT_TRUE(Img.recordImportStub(Entry + 0x100, 1));
      }
    }
    if (Mutation == 9) {
      // A sibling function also exports the continuation value to an opaque
      // call. Its separate use must veto narrowing this address's entry role.
      const std::array<uint8_t, 13> Foreign{
          0x48, 0x8d, 0x0d, 0x19, 0xff, 0xff, 0xff, // lea rcx,Target
          0xe8, 0x54, 0,    0,    0,                // call foreign import
          0xc3};
      std::copy(Foreign.begin(), Foreign.end(),
                Img.Segments[0].Data.begin() + 0x100);
      Img.Symbols.push_back(Symbol::makeFunc(Entry + 0x100, Foreign.size()));
      Import Opaque;
      Opaque.Name = "opaque_function";
      Opaque.Module = "other.dll";
      Img.Imports.push_back(Opaque);
      ASSERT_TRUE(Img.recordImportStub(Entry + 0x160, 1));
    }
    if (Mutation == 13) {
      // Saving the current SP and loading it need not share a basic block.
      auto &Bytes = Img.Segments[0].Data;
      const std::array<uint8_t, 5> Jump{0xe9, 0x52, 0, 0, 0};
      std::copy(Jump.begin(), Jump.end(), Bytes.begin() + 9);
      const std::array<uint8_t, 19> CallBlock{
          0x48, 0x8d, 0x15, 0xb9, 0xff, 0xff, 0xff, // lea rdx,Target
          0x48, 0x8b, 0x4c, 0x24, 0x20,             // mov rcx,[rsp+32]
          0xe8, 0x0f, 0x01, 0,    0,                // call Stub
          0xeb, 0xad};                              // jmp Target
      std::copy(CallBlock.begin(), CallBlock.end(), Bytes.begin() + 0x60);
      Img.Symbols[0].Size = 0x80;
      Img.ExceptionMetadata.Functions[0].CodeRange.End = Entry + 0x80;
      Img.ExceptionMetadata.rebuildIndex();
    }
    if (Mutation == 14) {
      // A complete-CFG proof scans more work than the address-use inventory.
      // One large straight-line block must not exhaust that separate budget.
      auto &Text = Img.Segments[0];
      Text.Size = 0x1300;
      Text.Data.resize(Text.Size, 0xcc);
      const std::array<uint8_t, 5> Jump{0xe9, 0xf2, 1, 0, 0};
      std::copy(Jump.begin(), Jump.end(), Text.Data.begin() + 9);
      std::fill(Text.Data.begin() + 0x200, Text.Data.begin() + 0x1200, 0x90);
      std::vector<uint8_t> CallBlock{0x48, 0x8d, 0x15, 0,    0,    0, 0, 0x48,
                                     0x8b, 0x4c, 0x24, 0x20, 0xe8, 0, 0, 0,
                                     0,    0xe9, 0,    0,    0,    0};
      auto Relative = [&](unsigned At, va_t Next, va_t To) {
        const auto Bits = static_cast<uint32_t>(To - Next);
        for (unsigned I = 0; I != 4; ++I)
          CallBlock[At + I] = static_cast<uint8_t>(Bits >> (8 * I));
      };
      Relative(3, Entry + 0x1207, Target);
      Relative(13, Entry + 0x1211, Stub);
      Relative(18, Entry + 0x1216, Target);
      std::copy(CallBlock.begin(), CallBlock.end(), Text.Data.begin() + 0x1200);
      Img.Symbols[0].Size = Text.Size;
      Img.ExceptionMetadata.Functions[0].CodeRange.End = Entry + Text.Size;
      Img.ExceptionMetadata.rebuildIndex();
    }
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::X64));
    Dec.configureFor(Img);
    std::set<va_t> Entries{Entry, Stub};
    if (Mutation == 6 || Mutation == 9)
      Entries.insert(Entry + 0x100);
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    LowFunc Low = Builder.build(Img, Dec, Entry, "unwind_frame");
    ASSERT_TRUE(Low.OrdinaryModuleAnalysisRoots.count(Target));
    ASSERT_EQ(handsX87StateOver(Low, Entry + 0x15), Mutation == 16);
    if (Mutation == 4)
      Entries.insert(Target); // an independently published function entry
    std::vector<LowFunc> Bodies{Low};
    if (Mutation == 11)
      Bodies.front().TruncatedPathAddresses.push_back(Entry + 0x100);
    if (Mutation == 12)
      Entries.insert(Entry + 0x100); // an uninspected non-import body
    if (Mutation == 9)
      Bodies.push_back(Builder.build(Img, Dec, Entry + 0x100, "foreign_user"));
    auto Evidence =
        pipeline_detail::collectWindowsEHContinuationRootsForTesting(
            Img, Bodies, Entries,
            Mutation == 5 ? std::optional<size_t>{0} : std::nullopt,
            /*CompleteModule=*/Mutation != 7);
    if (Mutation != 0 && Mutation < 13) {
      EXPECT_TRUE(Evidence.LocalUnwindsByOwner.empty());
      EXPECT_THROW(
          LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF),
          std::exception);
      continue;
    }
    ASSERT_TRUE(Evidence.AnalysisComplete);
    ASSERT_EQ(Evidence.LocalUnwindsByOwner[Entry].size(), 1u);
    if (Mutation == 14) {
      const auto Limited =
          pipeline_detail::collectWindowsEHContinuationRootsForTesting(
              Img, Bodies, Entries, size_t{4096}, true);
      EXPECT_TRUE(Limited.AnalysisComplete);
      EXPECT_TRUE(Limited.LocalUnwindsByOwner.empty());
    }
    Low.SEHLocalUnwindContinuations = Evidence.LocalUnwindsByOwner[Entry];
    EXPECT_EQ(Low.SEHLocalUnwindContinuations.front().FrameOffset, -40);
    EXPECT_NO_THROW({
      auto Med =
          LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF);
      EXPECT_TRUE(verifyMedFunc(Med, "local-unwind-frame"));
      if (Mutation == 15) {
        const auto Resume = llvm::find_if(Med.Blocks, [&](const auto &Block) {
          return Block.StartAddr == Target;
        });
        ASSERT_NE(Resume, Med.Blocks.end());
        const auto Stack = llvm::find_if(Resume->Ops, [&](const auto &Op) {
          return Op.Output.Kind == MedVar::Reg &&
                 Op.Output.RegOff == x86reg::RSP;
        });
        ASSERT_NE(Stack, Resume->Ops.end());
        EXPECT_EQ(Stack->Opcode, NdOp::INT_SUB);
        ASSERT_EQ(Stack->NumInputs, 2u);
        EXPECT_TRUE(Stack->Inputs[1].isConst());
        EXPECT_EQ(Stack->Inputs[1].ConstVal, 40u);
      }
    });
    // With the image the converter authenticates the runtime import, and
    // the saved-frame protocol certifies the call (SEHLocalUnwindProtocol.h):
    // it becomes the jump it makes, which enters Target as an ordinary edge.
    // No scope it leaves has a termination handler to call first.
    EXPECT_NO_THROW({
      LowToMedConverter Converter;
      Converter.setBinaryImage(&Img);
      auto Med = Converter.convert(Low, Arch::X64, BinaryFormat::COFF);
      EXPECT_TRUE(verifyMedFunc(Med, "local-unwind-exit"));
      ASSERT_EQ(Med.SEHLocalUnwindExits.size(), 1u);
      const MedSEHLocalUnwindExit &Exit = Med.SEHLocalUnwindExits.front();
      EXPECT_EQ(Exit.Target, Target);
      EXPECT_TRUE(Exit.Handlers.empty());
      const auto Resume = llvm::find_if(Med.Blocks, [&](const auto &Block) {
        return Block.StartAddr == Target;
      });
      ASSERT_NE(Resume, Med.Blocks.end());
      EXPECT_TRUE(llvm::any_of(Resume->Preds, [&](int Pred) {
        return llvm::any_of(Med.Blocks[Pred].Ops, [&](const MedOp &Op) {
          return Op.Addr == Exit.CallAddr && Op.Opcode == NdOp::BRANCH;
        });
      }));
      EXPECT_FALSE(llvm::any_of(Med.Blocks, [&](const auto &Block) {
        return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
          return Op.Opcode == NdOp::CALL && Op.NumInputs &&
                 Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Stub;
        });
      }));
    });
    // An unchanged call address cannot retain proof after its arguments change.
    auto Changed = Low;
    bool ChangedArgument = false;
    for (auto &Block : Changed.Blocks)
      for (auto &Op : Block.Ops)
        if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::COPY) &&
            Op.Output == NdVar::reg(x86reg::RCX, 8)) {
          Op.Opcode = NdOp::COPY;
          Op.Inputs[0] = NdVar::cst(0, 8);
          ChangedArgument = true;
        }
    ASSERT_TRUE(ChangedArgument);
    EXPECT_THROW(
        LowToMedConverter().convert(Changed, Arch::X64, BinaryFormat::COFF),
        std::exception);
    if (Mutation == 13 || Mutation == 14) {
      // The saved value is in a different block from the call. Binding just
      // the call block's prefix would miss a changed reaching store.
      auto ChangedStore = Low;
      bool FoundStore = false;
      for (auto &Block : ChangedStore.Blocks)
        if (Block.StartAddr == Entry)
          for (auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
              Op.Inputs[1] = NdVar::cst(0, 8);
              FoundStore = true;
            }
      ASSERT_TRUE(FoundStore);
      EXPECT_THROW(LowToMedConverter().convert(ChangedStore, Arch::X64,
                                               BinaryFormat::COFF),
                   std::exception);
    }
    // A certificate cannot be replayed against a different unwind frame.
    Low.SEHLocalUnwindContinuations.front().FrameOffset = -48;
    EXPECT_THROW(
        LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF),
        std::exception);
  }
}

TEST(CFGBuilderCoverage, LocalUnwindFrameProofInspectsCalleeWritesAndReturnPC) {
  constexpr va_t Entry = 0x140001000, Target = Entry + 0x80;
  constexpr va_t Leaf = Entry + 0x100, Stub = Entry + 0x180;
  constexpr va_t InnerVA = Entry + 0x140, GrandVA = Entry + 0x160;
  auto Make = [&] {
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = Entry - 0x1000;
    Img.Entry = Entry;
    Segment Text;
    Text.Name = ".text";
    Text.VA = Entry;
    Text.Size = 0x181;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0xcc);
    const std::vector<uint8_t> Caller{
        0x48, 0x83, 0xec, 0x38,                             // sub rsp,56
        0x48, 0x89, 0x64, 0x24, 0x28,                       // mov [rsp+40],rsp
        0x48, 0x89, 0xe2,                                   // mov rdx,rsp
        0xe8, 0xef, 0,    0,    0,                          // call Leaf
        0x48, 0x8d, 0x15, 0x68, 0,    0, 0,                 // lea rdx,Target
        0x48, 0x8b, 0x4c, 0x24, 0x28,                       // mov rcx,[rsp+40]
        0xe8, 0x5e, 1,    0,    0,                          // call Stub
        0xeb, 0x5c};                                        // jmp Target
    const std::vector<uint8_t> Body{0x55,                   // push rbp
                                    0x48, 0x83, 0xec, 0x20, // sub rsp,32
                                    0x48, 0x89, 0xd5,       // mov rbp,rdx
                                    0xc6, 0x45, 0x20, 1, // mov byte [rbp+32],1
                                    0x48, 0x83, 0xc4, 0x20, // add rsp,32
                                    0x5d, 0xc3};            // pop rbp; ret
    std::copy(Caller.begin(), Caller.end(), Text.Data.begin());
    std::copy(Body.begin(), Body.end(), Text.Data.begin() + 0x100);
    Text.Data[0x80] = 0x90;
    Text.Data[0x81] = 0xeb;
    Text.Data[0x82] = 0x0d;
    const std::array<uint8_t, 5> Return{0x48, 0x83, 0xc4, 0x38, 0xc3};
    std::copy(Return.begin(), Return.end(), Text.Data.begin() + 0x90);
    Text.Data[0xa0] = 0xeb;
    Text.Data[0xa1] = 0xee;
    Text.Data[0x180] = 0xc3;
    Img.Segments.push_back(std::move(Text));
    Img.Symbols.push_back(Symbol::makeFunc(Entry, 0xa2));
    Img.Symbols.push_back(Symbol::makeFunc(Leaf, Body.size()));
    Import I;
    I.Module = "VCRUNTIME140.dll";
    I.Name = "_local_unwind";
    Img.Imports.push_back(I);
    EXPECT_TRUE(Img.recordImportStub(Stub, 0));
    ExceptionFunction EH;
    EH.CodeRange = {Entry, Entry + 0xa2};
    EH.Encoding = ExceptionEncoding::X64UnwindV1;
    EH.UnwindVersion = 1;
    EH.UnwindFlags = 1;
    EH.PrologueSize = 4;
    EH.Personality = ExceptionPersonality::CSpecificHandler;
    UnwindOperation Alloc;
    Alloc.Kind = UnwindOperationKind::AllocateSmall;
    Alloc.CodeOffset = 4;
    Alloc.StackOffset = 56;
    EH.UnwindOperations.push_back(Alloc);
    EH.SEH.emplace();
    SEHScopeRecord Scope;
    Scope.GuardedRange = {Target, Target + 1};
    Scope.Kind = SEHScopeKind::CatchAll;
    Scope.HandlerVA = Entry + 0xa0;
    EH.SEH->Scopes.push_back(Scope);
    Img.ExceptionMetadata.Functions.push_back(EH);
    Img.ExceptionMetadata.rebuildIndex();
    return Img;
  };
  for (unsigned Mutation = 0; Mutation != 40; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Img = Make();
    auto &Bytes = Img.Segments[0].Data;
    if (Mutation == 1)
      Bytes[0x10a] = 0x28; // partial overwrite of the saved SP
    if (Mutation == 2)
      Bytes[0x107] = 0xcd; // mov rbp,rcx: unknown write address
    if (Mutation == 3) {
      const std::vector<uint8_t> Body{
          0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89,
          0xd5, 0xc6, 0x44, 0x24, 0x28, 1, // byte store to the pushed return PC
          0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3};
      std::copy(Body.begin(), Body.end(), Bytes.begin() + 0x100);
      Img.Symbols[1].Size = Body.size();
    }
    if (Mutation == 4)
      Bytes[0x10f] = 0x18; // wrong returning SP
    if (Mutation == 5) {
      const std::vector<uint8_t> Body{
          0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd5, 0xe8, 0x73,
          0,    0,    0, // an opaque nested call cannot borrow a body contract
          0xc6, 0x45, 0x20, 1,    0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3};
      std::copy(Body.begin(), Body.end(), Bytes.begin() + 0x100);
      Img.Symbols[1].Size = Body.size();
    }
    if (Mutation == 11 || Mutation == 12 || Mutation == 20) {
      std::vector<uint8_t> Body{
          0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd5, 0x85, 0xc9,
          0x74, 0x0a, // two separately returning paths
          0xc6, 0x45, 0x20, 1,    0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3,
          0xc6, 0x45, 0x21, 2,    0x48, 0x83, 0xc4, 0x20, 0x5d, 0xc3};
      if (Mutation == 12 || Mutation == 20)
        Body[24] = 0x28; // the other return must also preserve the saved SP
      std::copy(Body.begin(), Body.end(), Bytes.begin() + 0x100);
      Img.Symbols[1].Size = Body.size();
    }
    if (Mutation == 23 || Mutation == 24) {
      std::copy_backward(Bytes.begin() + 0x11, Bytes.begin() + 0x24,
                         Bytes.begin() + 0x28);
      const std::array<uint8_t, 4> Branch{0x85, 0xc9, 0x74, 0x3b};
      std::copy(Branch.begin(), Branch.end(), Bytes.begin() + 0x11);
      Bytes[0x18] = 0x64; // lea rdx,Target
      Bytes[0x22] = 0x5a; // call Stub
      Bytes[0x27] = 0x58; // jmp Target
      const std::array<uint8_t, 7> Arm{
          0xc6, 0x44, 0x24, static_cast<uint8_t>(Mutation == 24 ? 40 : 32),
          1,    0xeb, 0xbe}; // byte store; jmp back to the local-unwind setup
      std::copy(Arm.begin(), Arm.end(), Bytes.begin() + 0x50);
    }
    if (Mutation >= 25) {
      std::vector<uint8_t> Body{0x55, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89,
                                0xd5, 0xe8, 0x33, 0,    0,    0, // call InnerVA
                                0xc6, 0x45, 0x20, 1,    0x48, 0x83, 0xc4,
                                0x20, 0x5d, 0xc3};
      if (Mutation == 38)
        Body.insert(Body.begin() + 13,
                    {0x48, 0x89, 0xea,      // mov rdx,rbp
                     0xe8, 0x2b, 0, 0, 0}); // second independent invocation
      if (Mutation == 39)
        Body.insert(Body.begin() + 13,
                    {0x48, 0x8d, 0x55, 8,   // lea rdx,[rbp+8]
                     0xe8, 0x2a, 0, 0, 0}); // same body, overlapping borrow
      std::copy(Body.begin(), Body.end(), Bytes.begin() + 0x100);
      Img.Symbols[1].Size = Body.size();
      std::vector<uint8_t> Inner{0xc6, 0x42, 0x21, 2, 0xc3};
      if (Mutation == 26)
        Inner[2] = 0x28; // nested overwrite of the caller's saved SP
      if (Mutation == 27)
        Inner = {0xc6, 0x44, 0x24, 0x30, 1, 0xc3}; // outer return PC
      if (Mutation == 28)
        Inner = {0xc6, 0x04, 0x24, 1, 0xc3}; // current return PC
      if (Mutation == 29)
        Inner = {0xe8, 0xfb, 0xff, 0xff, 0xff, 0xc3}; // recursion
      if (Mutation == 31)
        Inner = {0x48, 0x89, 0xcd, 0xc3}; // clobber the outer RBP alias
      if (Mutation == 32)
        Inner = {0x85, 0xc9, 0x74, 5,    0xc6, 0x42, 0x21, 2,
                 0xc3, 0xc6, 0x42, 0x28, 2,    0xc3}; // only one arm clobbers
      if (Mutation == 33)
        Inner = {0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89,
                 0xd7, 0xe8, 0x13, 0,    0,    0, // third checked callee
                 0x48, 0x83, 0xc4, 0x20, 0x5f, 0xc3};
      if (Mutation == 34)
        Inner = {0x48, 0x83, 0xc4, 0x38, 0xe8,
                 0x17, 0,    0,    0, // CALL itself overwrites the outer PC
                 0x48, 0x83, 0xec, 0x38, 0xc3};
      if (Mutation == 35)
        Inner = {0xe8, 0xbb, 0xff, 0xff, 0xff, 0xc3}; // mutual recursion
      std::copy(Inner.begin(), Inner.end(), Bytes.begin() + 0x140);
      Img.Symbols.push_back(Symbol::makeFunc(InnerVA, Inner.size()));
      const std::array<uint8_t, 5> Grand{0xc6, 0x42, 0x22, 3, 0xc3};
      std::copy(Grand.begin(), Grand.end(), Bytes.begin() + 0x160);
      Img.Symbols.push_back(Symbol::makeFunc(GrandVA, Grand.size()));
    }
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::X64));
    std::set<va_t> Entries{Entry, Leaf, Stub};
    if (Mutation >= 25) {
      Entries.insert(InnerVA);
      Entries.insert(GrandVA);
    }
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    auto Caller = Builder.build(Img, Dec, Entry, "caller");
    auto Callee = Builder.build(Img, Dec, Leaf, "leaf");
    ASSERT_TRUE(Caller.hasCompleteLiftCoverage());
    ASSERT_TRUE(Callee.hasCompleteLiftCoverage());
    if (Mutation == 6)
      Callee.CalleePopBytes = 8;
    if (Mutation == 7)
      Callee.TruncatedPathAddresses.push_back(Leaf);
    if (Mutation == 8)
      Callee.Blocks.back().InstructionBoundaries.back().Control =
          LowInstructionControl::ConditionalReturn;
    if (Mutation == 9)
      Callee.Blocks.back().Succs.push_back(999);
    if (Mutation == 13)
      Callee.OrdinaryModuleAnalysisRoots.insert(Leaf + 1);
    if (Mutation == 14)
      Callee.ExceptionMetadata.emplace().SEH.emplace();
    if (Mutation == 15)
      Callee.Blocks.back().InstructionBoundaries.back().Immediate = 8;
    if (Mutation == 17)
      Callee.Blocks.front().InstructionBoundaries.erase(
          Callee.Blocks.front().InstructionBoundaries.begin());
    if (Mutation == 18)
      ++Callee.Blocks.front().InstructionBoundaries.front().FirstOp;
    if (Mutation == 19)
      ++Callee.Blocks.front().InstructionBoundaries.front().Address;
    if (Mutation == 20) {
      // Removing both sides of an edge preserves graph symmetry, but cannot
      // erase the decoded branch's path through a saved-SP overwrite.
      auto &Branch = Callee.Blocks.front();
      ASSERT_EQ(Branch.Ops.back().Opcode, NdOp::COND_BR);
      const va_t Target = Branch.Ops.back().Inputs[0].Offset;
      auto Arm = llvm::find_if(Callee.Blocks, [&](const auto &Block) {
        return Block.StartAddr == Target;
      });
      ASSERT_NE(Arm, Callee.Blocks.end());
      std::erase(Branch.Succs, Arm->Id);
      std::erase(Arm->Preds, Branch.Id);
    }
    if (Mutation == 21)
      Caller.Blocks.front().InstructionBoundaries.erase(
          Caller.Blocks.front().InstructionBoundaries.begin());
    if (Mutation == 22)
      ++Caller.Blocks.front().InstructionBoundaries.front().FirstOp;
    if (Mutation == 24) {
      // A dropped caller arm must not hide the write that invalidates the
      // saved SP. Removing its incoming and outgoing edges leaves a symmetric
      // graph, but the decoded conditional branch still targets the arm.
      const auto Arm = llvm::find_if(Caller.Blocks, [&](const auto &Block) {
        return Block.StartAddr == Entry + 0x50;
      });
      ASSERT_NE(Arm, Caller.Blocks.end());
      const int Id = Arm->Id;
      Caller.Blocks.erase(Arm);
      for (auto &Block : Caller.Blocks) {
        std::erase(Block.Preds, Id);
        std::erase(Block.Succs, Id);
      }
    }
    std::map<va_t, const LowFunc *> Callees{{Leaf, &Callee}};
    LowFunc Inner, Grand;
    if (Mutation >= 25) {
      Inner = Builder.build(Img, Dec, InnerVA, "inner");
      Grand = Builder.build(Img, Dec, GrandVA, "grand");
      ASSERT_TRUE(Inner.hasCompleteLiftCoverage());
      ASSERT_TRUE(Grand.hasCompleteLiftCoverage());
      if (Mutation == 36)
        Inner.TruncatedPathAddresses.push_back(InnerVA);
      if (Mutation != 30)
        Callees.emplace(InnerVA, &Inner);
      Callees.emplace(GrandVA, &Grand);
    }
    size_t Budget = 100000;
    const auto Opaque =
        proveLowSEHFrames(Caller, getTargetRegInfo(Arch::X64), Budget);
    EXPECT_TRUE(Opaque.Calls.empty());
    Budget = Mutation == 10   ? 0
             : Mutation == 16 ? 1
             : Mutation == 37 ? 50
                              : 100000;
    auto Proof = proveLowSEHFrames(Caller, getTargetRegInfo(Arch::X64), Budget,
                                   &Callees);
    if (Mutation != 0 && Mutation != 11 && Mutation != 23 && Mutation != 25 &&
        Mutation != 33 && Mutation != 38) {
      EXPECT_TRUE(Proof.Calls.empty());
      continue;
    }
    ASSERT_EQ(Proof.Calls.size(), 1u);
    EXPECT_EQ(Proof.Calls.begin()->second, -56);
    std::vector<va_t> Dependencies{Leaf};
    if (Mutation >= 25)
      Dependencies.push_back(InnerVA);
    if (Mutation == 33)
      Dependencies.push_back(GrandVA);
    EXPECT_EQ(Proof.CalleeDependencies, Dependencies);
    std::vector<LowFunc> Bodies{Caller, Callee};
    if (Mutation >= 25) {
      Bodies.push_back(Inner);
      Bodies.push_back(Grand);
    }
    auto Evidence =
        pipeline_detail::collectWindowsEHContinuationRootsForTesting(
            Img, Bodies, Entries, std::nullopt, true);
    ASSERT_EQ(Evidence.LocalUnwindsByOwner[Entry].size(), 1u);
    Caller.SEHLocalUnwindContinuations = Evidence.LocalUnwindsByOwner[Entry];
    LowToMedConverter Converter;
    Converter.setSEHFrameCallees(&Callees);
    EXPECT_NO_THROW({
      auto Med = Converter.convert(Caller, Arch::X64, BinaryFormat::COFF);
      EXPECT_TRUE(verifyMedFunc(Med, "leaf-frame"));
    });
    // A saved receipt cannot survive a missing or edited callee, even when
    // every caller instruction, root and unwind record is unchanged.
    EXPECT_THROW(
        LowToMedConverter().convert(Caller, Arch::X64, BinaryFormat::COFF),
        std::exception);
    if (Mutation >= 25) {
      Callees.erase(InnerVA);
      EXPECT_THROW(Converter.convert(Caller, Arch::X64, BinaryFormat::COFF),
                   std::exception);
      Callees.emplace(InnerVA, &Inner);
      Inner.Blocks.front().InstructionBoundaries.front().Immediate = 99;
      EXPECT_THROW(Converter.convert(Caller, Arch::X64, BinaryFormat::COFF),
                   std::exception);
      Inner.Blocks.front().InstructionBoundaries.front().Immediate.reset();
      if (Mutation == 33) {
        Callees.erase(GrandVA);
        EXPECT_THROW(Converter.convert(Caller, Arch::X64, BinaryFormat::COFF),
                     std::exception);
        Callees.emplace(GrandVA, &Grand);
      }
    }
    const auto Original = Callee;
    bool ChangedStore = false;
    for (auto &Block : Callee.Blocks)
      for (auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
            Op.Inputs[1].isConst()) {
          Op.Inputs[1] = NdVar::cst(3, 1);
          ChangedStore = true;
        }
    ASSERT_TRUE(ChangedStore);
    EXPECT_THROW(Converter.convert(Caller, Arch::X64, BinaryFormat::COFF),
                 std::exception);
    Callee = Original;
    Callee.CalleePopBytes = 8;
    EXPECT_NE(Proof.DependencyDigest,
              lowSEHFrameDependencyDigest(Caller, Proof.CalleeDependencies,
                                          &Callees));
    EXPECT_THROW(Converter.convert(Caller, Arch::X64, BinaryFormat::COFF),
                 std::exception);
  }
}

TEST(CFGBuilderCoverage,
     LocalUnwindCalleeDepthAndWorkLimitsDoNotPublishPartialFacts) {
  constexpr va_t Entry = 0x140001000;
  for (unsigned Depth : {1u, 2u, 16u, 17u, 20u}) {
    SCOPED_TRACE(Depth);
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = Entry - 0x1000;
    Img.Entry = Entry;
    Segment Text;
    Text.Name = ".text";
    Text.VA = Entry;
    Text.Size = 0x801;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0xcc);
    const std::vector<uint8_t> Caller{
        0x48, 0x83, 0xec, 0x38,       // sub rsp,56
        0x48, 0x89, 0x64, 0x24, 0x28, // mov [rsp+40],rsp
        0xe8, 0xf2, 0,    0,    0,    // call first helper
        0x48, 0x8b, 0x4c, 0x24, 0x28, // mov rcx,[rsp+40]
        0xe8, 0xe8, 7,    0,    0, // call opaque target with the restored frame
        0x48, 0x83, 0xc4, 0x38, 0xc3};
    std::copy(Caller.begin(), Caller.end(), Text.Data.begin());
    Img.Symbols.push_back(Symbol::makeFunc(Entry, Caller.size()));
    std::set<va_t> Entries{Entry, Entry + 0x800};
    for (unsigned I = 0; I != Depth; ++I) {
      const unsigned Offset = 0x100 + I * 16;
      const std::vector<uint8_t> Body =
          I + 1 == Depth
              ? std::vector<uint8_t>{0xc3}
              : std::vector<uint8_t>{0x48, 0x83, 0xec, 0x28, 0xe8, 7,    0,
                                     0,    0,    0x48, 0x83, 0xc4, 0x28, 0xc3};
      std::copy(Body.begin(), Body.end(), Text.Data.begin() + Offset);
      Img.Symbols.push_back(Symbol::makeFunc(Entry + Offset, Body.size()));
      Entries.insert(Entry + Offset);
    }
    Text.Data[0x800] = 0xc3;
    Img.Segments.push_back(std::move(Text));
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::X64));
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    auto Function = Builder.build(Img, Dec, Entry, "caller");
    ASSERT_TRUE(Function.hasCompleteLiftCoverage());
    std::map<va_t, LowFunc> Bodies;
    std::map<va_t, const LowFunc *> Callees;
    for (unsigned I = 0; I != Depth; ++I) {
      const va_t Address = Entry + 0x100 + I * 16;
      auto &Body = Bodies[Address];
      Body = Builder.build(Img, Dec, Address, "helper");
      ASSERT_TRUE(Body.hasCompleteLiftCoverage());
      Callees.emplace(Address, &Body);
    }
    for (size_t InitialWork : {size_t(500000), size_t(32)}) {
      SCOPED_TRACE(InitialWork);
      size_t Work = InitialWork;
      const auto Proof = proveLowSEHFrames(
          Function, getTargetRegInfo(Arch::X64), Work, &Callees);
      if (Depth <= 16 && InitialWork == 500000) {
        ASSERT_EQ(Proof.Calls.size(), 1u);
        EXPECT_EQ(Proof.Calls.begin()->second, -56);
        EXPECT_EQ(Proof.CalleeDependencies.size(), Depth);
      } else
        EXPECT_TRUE(Proof.Calls.empty());
    }
  }
}

TEST(CFGBuilderCoverage,
     RoutesExactLocalUnwindTargetFromUnlistedHelperToUniqueSEHOwner) {
  constexpr va_t SourceVA = 0x140001000;
  constexpr va_t DeclaredFinallyVA = SourceVA + 0x80;
  constexpr va_t OwnerVA = SourceVA + 0x100;
  constexpr va_t TargetVA = SourceVA + 0x120;
  constexpr va_t StubVA = SourceVA + 0x180;

  auto MakeImage = [&]() {
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = 0x140000000;
    Img.Entry = SourceVA;

    Segment Text;
    Text.Name = ".text";
    Text.VA = SourceVA;
    Text.Size = 0x200;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0xcc);
    const std::vector<uint8_t> HelperBytes{
        0x48, 0x8d, 0x15, 0x19, 0x01, 0x00, 0x00, // lea rdx, TargetVA
        0xe8, 0x74, 0x01, 0x00, 0x00,             // call StubVA
        0xc3};                                    // ret
    std::copy(HelperBytes.begin(), HelperBytes.end(), Text.Data.begin());
    Text.Data[DeclaredFinallyVA - SourceVA] = 0xc3;
    Text.Data[OwnerVA - SourceVA] = 0xc3;
    Text.Data[TargetVA - SourceVA] = 0xc3;
    Text.Data[StubVA - SourceVA] = 0xc3;
    Img.Segments.push_back(std::move(Text));

    Section TextSection;
    TextSection.Name = ".text";
    TextSection.VA = SourceVA;
    TextSection.Size = 0x200;
    TextSection.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Img.Sections.push_back(std::move(TextSection));
    Img.KnownCodeRanges.emplace_back(SourceVA, SourceVA + HelperBytes.size());
    Img.KnownCodeRanges.emplace_back(DeclaredFinallyVA, DeclaredFinallyVA + 1);
    Img.KnownCodeRanges.emplace_back(OwnerVA, OwnerVA + 0x40);
    Img.KnownCodeRanges.emplace_back(StubVA, StubVA + 1);

    Import LocalUnwind;
    LocalUnwind.Module = "VCRUNTIME140.dll";
    LocalUnwind.Name = "_local_unwind";
    Img.Imports.push_back(std::move(LocalUnwind));
    EXPECT_TRUE(Img.recordImportStub(StubVA, 0));

    ExceptionFunction Owner;
    Owner.CodeRange = {OwnerVA, OwnerVA + 0x40};
    Owner.Kind = RuntimeFunctionKind::Primary;
    Owner.Encoding = ExceptionEncoding::X64UnwindV1;
    Owner.ParseStatus = ExceptionParseStatus::Complete;
    Owner.Personality = ExceptionPersonality::CSpecificHandler;
    Owner.SEH.emplace();
    SEHScopeRecord Scope;
    Scope.GuardedRange = {OwnerVA, TargetVA};
    Scope.Kind = SEHScopeKind::Finally;
    Scope.FilterOrFinallyVA = DeclaredFinallyVA;
    Scope.HandlerVA = DeclaredFinallyVA;
    Owner.SEH->Scopes.push_back(Scope);
    Img.ExceptionMetadata.Functions.push_back(std::move(Owner));

    ExceptionFunction Helper;
    Helper.CodeRange = {SourceVA, SourceVA + HelperBytes.size()};
    Helper.Kind = RuntimeFunctionKind::Primary;
    Helper.Encoding = ExceptionEncoding::X64UnwindV1;
    Helper.ParseStatus = ExceptionParseStatus::Complete;
    Img.ExceptionMetadata.Functions.push_back(std::move(Helper));
    return Img;
  };

  auto BuildHelper = [&](BinaryImage &Img) {
    Decoder Dec;
    EXPECT_TRUE(Dec.init(Arch::X64));
    CFGBuilder Builder;
    const std::set<va_t> FunctionEntries{SourceVA, DeclaredFinallyVA, OwnerVA,
                                         StubVA};
    Builder.setKnownFuncEntries(&FunctionEntries);
    return Builder.build(Img, Dec, SourceVA, "local_unwind_helper");
  };

  const std::set<va_t> FunctionEntries{SourceVA, DeclaredFinallyVA, OwnerVA,
                                       StubVA};
  BinaryImage PositiveImage = MakeImage();
  const LowFunc Positive = BuildHelper(PositiveImage);
  ASSERT_EQ(Positive.CodeRefTargets, (std::vector<va_t>{TargetVA}));
  const auto PositiveRoots =
      pipeline_detail::collectWindowsEHContinuationRootsForTesting(
          PositiveImage, {Positive}, FunctionEntries);
  ASSERT_TRUE(PositiveRoots.AnalysisComplete);
  EXPECT_EQ(PositiveRoots.RootsByOwner,
            (std::map<va_t, std::set<va_t>>{{OwnerVA, {TargetVA}}}));

  // A coarse executable import range cannot supply the exact callee identity
  // required by the local-unwind ABI proof.
  BinaryImage RangeOnlyImage = MakeImage();
  RangeOnlyImage.ImportStubIndices.clear();
  ASSERT_TRUE(RangeOnlyImage.recordImportStubRange(StubVA, 1));
  const LowFunc RangeOnly = BuildHelper(RangeOnlyImage);
  const auto RangeOnlyRoots =
      pipeline_detail::collectWindowsEHContinuationRootsForTesting(
          RangeOnlyImage, {RangeOnly}, FunctionEntries);
  ASSERT_TRUE(RangeOnlyRoots.AnalysisComplete);
  EXPECT_TRUE(RangeOnlyRoots.RootsByOwner.empty());

  // Two complete owners covering one target are an ambiguity, never a reason
  // to choose whichever record happens to appear first.
  BinaryImage AmbiguousImage = MakeImage();
  ExceptionFunction Ambiguous =
      AmbiguousImage.ExceptionMetadata.Functions.front();
  Ambiguous.CodeRange = {OwnerVA - 0x10, OwnerVA + 0x40};
  AmbiguousImage.ExceptionMetadata.Functions.push_back(std::move(Ambiguous));
  const LowFunc AmbiguousHelper = BuildHelper(AmbiguousImage);
  const auto AmbiguousRoots =
      pipeline_detail::collectWindowsEHContinuationRootsForTesting(
          AmbiguousImage, {AmbiguousHelper}, FunctionEntries);
  ASSERT_TRUE(AmbiguousRoots.AnalysisComplete);
  EXPECT_TRUE(AmbiguousRoots.RootsByOwner.empty());
}

TEST(CFGBuilderCoverage, SkipsEHReturnedCodeWhenRefsAreOnlyFunctionEntries) {
  constexpr va_t EntryVA = 0x140001000;
  constexpr va_t CalleeVA = 0x140002000;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;
  Img.Entry = EntryVA;
  Segment Text;
  Text.Name = ".text";
  Text.VA = EntryVA;
  Text.Size = 0x10;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0xc3);
  Img.Segments.push_back(std::move(Text));
  Img.KnownCodeRanges.emplace_back(EntryVA, EntryVA + 0x10);
  Img.KnownCodeRanges.emplace_back(CalleeVA, CalleeVA + 1);

  ExceptionFunction Owner;
  Owner.CodeRange = {EntryVA, EntryVA + 0x10};
  Owner.Kind = RuntimeFunctionKind::Primary;
  Owner.Encoding = ExceptionEncoding::X64UnwindV1;
  Owner.ParseStatus = ExceptionParseStatus::Complete;
  Owner.Cxx.emplace();
  Owner.Cxx->NativeEncoding = CxxExceptionInfo::Encoding::FH3;
  Img.ExceptionMetadata.Functions.push_back(std::move(Owner));

  LowFunc Func;
  Func.Entry = EntryVA;
  Func.CodeRefTargets = {CalleeVA};
  const std::set<va_t> FunctionEntries{EntryVA, CalleeVA};
  const auto Roots =
      pipeline_detail::collectWindowsEHContinuationRootsForTesting(
          Img, {Func}, FunctionEntries, /*TestBudget=*/0);
  ASSERT_TRUE(Roots.AnalysisComplete)
      << "ordinary call targets must not start returned-code dataflow";
  EXPECT_TRUE(Roots.RootsByOwner.empty());
}

TEST(FuncDetectorCoverage,
     PreservesVerifiedMachODirectCallInsideBroadRangeAcrossX86) {
  constexpr va_t ImageVA = 0x1000;
  constexpr va_t HelperVA = ImageVA + 0x10;
  constexpr va_t InvalidVA = ImageVA + 0x18;

  auto CheckArchitecture = [&](Arch TargetArch, Bitness TargetBits) {
    BinaryImage Img;
    Img.Arch = TargetArch;
    Img.Bits = TargetBits;
    Img.Format = BinaryFormat::MachO;
    Img.Base = ImageVA;
    Img.Entry = ImageVA;

    Segment Text;
    Text.Name = "__TEXT";
    Text.VA = ImageVA;
    Text.Size = 0x19;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data = {
        0xe8, 0x0b, 0x00, 0x00, 0x00, // call HelperVA
        0xe8, 0x0e, 0x00, 0x00, 0x00, // call InvalidVA
        0xc3,                         // ret
        0x90, 0x90, 0x90, 0x90, 0x90,
        0xb8, 0x2a, 0x00, 0x00, 0x00, // mov eax, 42
        0xc3,                         // ret
        0x90, 0x90,
        0x0f, // truncated two-byte opcode
    };
    Img.Segments.push_back(std::move(Text));

    Symbol Covering = Symbol::makeFunc(ImageVA, 0x19);
    Covering.Name = "_main";
    Img.Symbols.push_back(std::move(Covering));
    Img.Exports.push_back({"_main", 0, ImageVA});
    Img.KnownCodeRanges.emplace_back(ImageVA, ImageVA + 0x19);

    Decoder Dec;
    ASSERT_TRUE(Dec.init(TargetArch));
    FuncDetector Detector;
    auto Functions = Detector.detect(Img, Dec);

    EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                            [=](const auto &F) { return F.first == ImageVA; }),
              1u);
    EXPECT_EQ(std::count_if(Functions.begin(), Functions.end(),
                            [=](const auto &F) { return F.first == HelperVA; }),
              1u)
        << "arch=" << static_cast<int>(TargetArch);
    EXPECT_EQ(
        std::count_if(Functions.begin(), Functions.end(),
                      [=](const auto &F) { return F.first == InvalidVA; }),
        0u)
        << "arch=" << static_cast<int>(TargetArch);
  };

  CheckArchitecture(Arch::X64, Bitness::Bits64);
  CheckArchitecture(Arch::X86, Bitness::Bits32);
}

TEST(CFGBuilderCoverage, StopsAtTrapTerminatorBeforeEmbeddedData) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;

  Segment Text;
  Text.VA = Img.Base + 0x1000;
  Text.Size = 2;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {0xcc, 0x61}; // int3; embedded POPA byte (invalid in x86-64)
  Img.Segments.push_back(std::move(Text));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  CFGBuilder Builder;
  LowFunc Function =
      Builder.build(Img, Dec, Img.Base + 0x1000, "trap_terminator");

  EXPECT_TRUE(Function.hasCompleteLiftCoverage());
  EXPECT_EQ(Function.DecodedInstructionCount, 1u);
  EXPECT_EQ(Function.LiftedInstructionCount, 1u);
}

TEST(CFGBuilderCoverage, DecodesOperandSizePrefixedFence) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x140000000;

  Segment Text;
  Text.VA = Img.Base + 0x1000;
  Text.Size = 5;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {0x66, 0x0f, 0xae, 0xf8, 0xc3}; // 66 sfence; ret
  Img.Segments.push_back(std::move(Text));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  DecodedInsn Fence{};
  ASSERT_EQ(Dec.decodeOne(Img.Segments[0].Data.data(),
                          Img.Segments[0].Data.size(), Img.Base + 0x1000,
                          Fence),
            4);
  ASSERT_NE(Fence.Raw, nullptr);
  EXPECT_EQ(Fence.Id, X86_INS_SFENCE);
  EXPECT_EQ(Fence.Raw->address, Img.Base + 0x1000);
  EXPECT_EQ(Fence.Raw->bytes[0], 0x66);

  Dec.setDetail(false);
  DecodedInsn LightFence{};
  EXPECT_EQ(Dec.decodeOneLight(Img.Segments[0].Data.data(),
                               Img.Segments[0].Data.size(), Img.Base + 0x1000,
                               LightFence),
            4);
  EXPECT_EQ(LightFence.Id, X86_INS_SFENCE);
  Dec.setDetail(true);

  CFGBuilder Builder;
  LowFunc Function =
      Builder.build(Img, Dec, Img.Base + 0x1000, "prefixed_fence");

  EXPECT_TRUE(Function.hasCompleteLiftCoverage());
  EXPECT_EQ(Function.DecodedInstructionCount, 2u);
  EXPECT_EQ(Function.LiftedInstructionCount, 2u);
}

TEST(MedLLVMEmitterAudit, RefusesUnhandledValueAndRetainsValidSourceIdentity) {
  MedFunc Func;
  Func.Entry = 0x140001000;
  Func.Name = "backend_audit_probe";
  Func.CC = CallingConv::SysV_AMD64;

  MedVar Output;
  Output.Kind = MedVar::Temp;
  Output.TheArch = Arch::X64;
  Output.Id = 1;
  Output.Size = 8;

  MedOp Intrinsic;
  Intrinsic.Opcode = NdOp::INTRINSIC;
  Intrinsic.Output = Output;
  Intrinsic.addInput(MedVar::makeConst(0xffff, 2));

  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.addInput(Output);

  MedBlock Block;
  Block.Id = 0;
  Block.Ops = {Intrinsic, Return};
  Func.Blocks.push_back(std::move(Block));

  llvm::LLVMContext Context;
  MedLLVMEmitter Emitter;
  EXPECT_THROW(Emitter.emit({Func}, Context, "backend-audit", Arch::X64),
               std::runtime_error);
  EXPECT_EQ(Emitter.unhandledValueIntrinsicCount(), 1u);
  Func.Blocks[0].Ops[0].Opcode = NdOp::COPY;
  Func.Blocks[0].Ops[0].Inputs[0] = MedVar::makeConst(7, Output.Size);
  auto Module = Emitter.emit({Func}, Context, "backend-audit", Arch::X64);
  ASSERT_NE(Module, nullptr);
  EXPECT_EQ(Emitter.unhandledValueIntrinsicCount(), 0u);
  llvm::Function *Emitted = Module->getFunction(Func.Name);
  ASSERT_NE(Emitted, nullptr);
  auto OriginalVA = rewrite_source::getOriginalVA(*Emitted);
  ASSERT_TRUE(static_cast<bool>(OriginalVA))
      << llvm::toString(OriginalVA.takeError());
  ASSERT_TRUE(OriginalVA->has_value());
  EXPECT_EQ(**OriginalVA, Func.Entry);
}

TEST_F(X86_64_CFGEntry, TrueEntryIsBlockZeroAndBackwardEdgeSurvives) {
  ASSERT_TRUE(fs::exists(testObj())) << "test_backward_entry.o not built";
  auto Run = liftToLowIR(testObj());
  ASSERT_EQ(Run.exitCode, 0) << Run.err;
  EXPECT_EQ(countOccurrences(Run.out, "=== LowIR Dump ==="), 1U)
      << "lift dump must have one stable representation:\n"
      << Run.out;

  std::string Dump = functionDump(Run.out, "test_backward_entry");
  ASSERT_FALSE(Dump.empty()) << Run.out;
  ParsedCfg Cfg = parseCfg(Dump);
  ASSERT_NE(Cfg.Entry, 0U) << Dump;
  ASSERT_TRUE(Cfg.Starts.count(0)) << Dump;
  EXPECT_EQ(Cfg.Starts.at(0), Cfg.Entry) << Dump;

  for (int Id = 0; Id < static_cast<int>(Cfg.Starts.size()); ++Id)
    EXPECT_TRUE(Cfg.Starts.count(Id)) << "missing block id " << Id << "\n"
                                      << Dump;

  ASSERT_TRUE(Cfg.Succs.count(0)) << Dump;
  bool HasBackwardEdge = false;
  for (int Succ : Cfg.Succs.at(0)) {
    ASSERT_TRUE(Cfg.Starts.count(Succ)) << Dump;
    HasBackwardEdge |= Cfg.Starts.at(Succ) < Cfg.Entry;
  }
  EXPECT_TRUE(HasBackwardEdge) << Dump;
}

TEST_F(X86_64_CFGEntry, MedSsaHasNoCallClobberDefinitionCollision) {
  auto Run = liftToMedIR(testObj());
  ASSERT_EQ(Run.exitCode, 0) << Run.err;
  EXPECT_EQ(countOccurrences(Run.out, "=== MedIR Dump ==="), 1U)
      << "lift dump must have one stable representation:\n"
      << Run.out;
  EXPECT_EQ(Run.err.find("call clobber duplicates explicit definition"),
            std::string::npos)
      << Run.err;
}

TEST_F(X86_64_CFGEntry, RemovedEmptyTargetLeavesNoOutOfRangeSuccessor) {
  auto Run = liftToMedIR(testObj());
  ASSERT_EQ(Run.exitCode, 0) << Run.err;
  std::string Dump = functionDump(Run.out, "test_unmapped_branch");
  ASSERT_FALSE(Dump.empty()) << Run.out;
  EXPECT_NE(Dump.find("block 0 succs=[]"), std::string::npos) << Dump;
  EXPECT_EQ(Run.err.find("invalid successor block id"), std::string::npos)
      << Run.err;
}

TEST_F(X86_64_CFGEntry, X87StateOpsAreSideEffectsAndPreserveIntegerResult) {
  auto Run = liftToLLVMIR(testObj());
  ASSERT_EQ(Run.exitCode, 0) << Run.err;
  EXPECT_EQ(Run.err.find("INTRINSIC unhandled intrinsic"), std::string::npos)
      << Run.err;

  std::string IR = llvmFunction(Run.out, "test_x87_state_ops");
  ASSERT_FALSE(IR.empty()) << Run.out;
  EXPECT_NE(IR.find("fninit"), std::string::npos) << IR;
  EXPECT_NE(IR.find("fnclex"), std::string::npos) << IR;
  EXPECT_EQ(IR.find("ret i64 0"), std::string::npos) << IR;
}

TEST_F(X86_64_CFGEntry, OptimizedAndUnoptimizedLLVMEmissionSucceed) {
  auto Optimized = liftToLLVMIR(testObj());
  ASSERT_EQ(Optimized.exitCode, 0) << Optimized.err;

  auto Unoptimized = liftToLLVMIRUnopt(testObj());
  ASSERT_EQ(Unoptimized.exitCode, 0) << Unoptimized.err;
}

TEST(CFGBuilderCoverage, LocalUnwindFrameProofIntersectsEveryPredecessor) {
  const auto SP = NdVar::reg(x86reg::RSP, 8);
  const auto Frame = NdVar::reg(x86reg::RCX, 8);
  const auto Address = NdVar::tmp(0, 8);
  const auto MakeOp = [](NdOp Opcode, NdVar Output,
                         std::initializer_list<NdVar> Inputs) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    return Op;
  };
  auto Make = [&] {
    LowFunc F;
    F.Entry = 0x1000;
    F.ModuleAnalysisRoots.insert(F.Entry);
    F.OrdinaryModuleAnalysisRoots.insert(F.Entry);
    F.Blocks.resize(4);
    for (size_t I = 0; I < 4; ++I) {
      auto &B = F.Blocks[I];
      B.Id = (I + 1) * 10;
      B.StartAddr = F.Entry + I * 0x100;
      B.EndAddr = B.StartAddr + 0x100;
    }
    F.Blocks[0].Succs = {20, 30};
    F.Blocks[1].Preds = F.Blocks[2].Preds = {10};
    F.Blocks[1].Succs = F.Blocks[2].Succs = {40};
    F.Blocks[3].Preds = {20, 30};
    F.Blocks[0].Ops = {MakeOp(NdOp::INT_SUB, SP, {SP, NdVar::cst(40, 8)}),
                       MakeOp(NdOp::INT_ADD, Address, {SP, NdVar::cst(32, 8)}),
                       MakeOp(NdOp::STORE, {}, {Address, SP})};
    F.Blocks[3].Ops = {MakeOp(NdOp::INT_ADD, Address, {SP, NdVar::cst(32, 8)}),
                       MakeOp(NdOp::LOAD, Frame, {Address}),
                       MakeOp(NdOp::CALL, {}, {NdVar::cst(0x2000, 8)})};
    return F;
  };
  for (unsigned Mutation = 0; Mutation != 21; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto F = Make();
    auto &Arm = F.Blocks[2];
    if (Mutation == 1 || Mutation == 3 || Mutation == 20) {
      Arm.Ops = {MakeOp(NdOp::INT_ADD, Address, {SP, NdVar::cst(32, 8)}),
                 MakeOp(Mutation == 20 ? NdOp::ATOMIC_XCHG : NdOp::STORE, {},
                        {Mutation == 3 ? NdVar::reg(x86reg::RDX, 8) : Address,
                         NdVar::cst(1, 1)})};
    }
    if (Mutation == 2)
      Arm.Ops = {MakeOp(NdOp::CALL, {}, {NdVar::cst(0x3000, 8)})};
    if (Mutation == 4)
      F.OrdinaryModuleAnalysisRoots.insert(Arm.StartAddr);
    if (Mutation == 5)
      F.ModuleAnalysisRoots.insert(F.Blocks[3].StartAddr);
    if (Mutation == 6)
      F.Blocks[3].Preds.pop_back();
    if (Mutation == 7)
      F.Blocks[0].Ops.pop_back();
    if (Mutation == 8 || Mutation == 9) {
      Arm.Preds.push_back(Arm.Id);
      Arm.Succs.push_back(Arm.Id);
      if (Mutation == 9)
        Arm.Ops = {MakeOp(NdOp::INT_SUB, SP, {SP, NdVar::cst(8, 8)})};
    }
    if (Mutation == 10)
      std::reverse(F.Blocks.begin(), F.Blocks.end());
    if (Mutation == 12)
      F.FunctionTemporaries.push_back({0, 8});
    if (Mutation == 13)
      F.Blocks[3].Ops.erase(F.Blocks[3].Ops.begin());
    if (Mutation == 14)
      Arm.Ops = {
          MakeOp(NdOp::COPY, NdVar::reg(x86reg::RSP, 4), {NdVar::cst(0, 4)})};
    if (Mutation == 15)
      Arm.ExceptionalPreds.push_back({10, 0});
    if (Mutation == 17)
      Arm.Ops = {MakeOp(NdOp::INT_ADD, SP, {SP, NdVar::cst(40, 8)}),
                 MakeOp(NdOp::INT_SUB, SP, {SP, NdVar::cst(40, 8)})};
    if (Mutation == 18)
      F.Blocks[0].Ops.insert(F.Blocks[0].Ops.begin(),
                             MakeOp(NdOp::CALL, {}, {NdVar::cst(0x3000, 8)}));
    // Give the synthetic dataflow graph complete, consistent instruction
    // boundaries and explicit branches. Only operations in one non-control
    // slice share temporaries; every call has its own source occurrence.
    for (auto &Block : F.Blocks) {
      const bool Conditional =
          Block.Id == 10 || (Block.Id == 30 && Block.hasSucc(Block.Id));
      if (Block.Id == 40)
        Block.Ops.push_back(
            MakeOp(NdOp::RETURN, {}, {NdVar::reg(x86reg::RAX, 8)}));
      else if (Conditional)
        Block.Ops.push_back(
            MakeOp(NdOp::COND_BR, {},
                   {NdVar::cst(0x1200, 8), NdVar::reg(x86reg::RCX, 1)}));
      else
        Block.Ops.push_back(MakeOp(NdOp::BRANCH, {}, {NdVar::cst(0x1300, 8)}));
      const auto IsControl = [](const LowOp &Op) {
        return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::BRANCH ||
               Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::RETURN;
      };
      va_t Address = Block.StartAddr;
      for (size_t First = 0; First < Block.Ops.size();) {
        size_t End = First + 1;
        if (!IsControl(Block.Ops[First]))
          while (End < Block.Ops.size() && !IsControl(Block.Ops[End]))
            ++End;
        LowInstructionBoundary Boundary;
        Boundary.Address = Address;
        Boundary.Size = End == Block.Ops.size() ? Block.EndAddr - Address : 1;
        Boundary.FirstOp = First;
        Boundary.OpCount = End - First;
        const auto &Op = Block.Ops[First];
        if (Op.Opcode == NdOp::CALL) {
          Boundary.Control = LowInstructionControl::Call;
          Boundary.ControlFlags = LowInstructionControlFlag::Call;
          Boundary.Immediate = Op.Inputs[0].Offset;
        } else if (Op.Opcode == NdOp::RETURN) {
          Boundary.Control = LowInstructionControl::Return;
          Boundary.ControlFlags = LowInstructionControlFlag::Return;
        } else if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
          Boundary.Control = LowInstructionControl::Branch;
          Boundary.ControlFlags = LowInstructionControlFlag::Branch;
          if (Op.Opcode == NdOp::COND_BR)
            Boundary.ControlFlags =
                Boundary.ControlFlags | LowInstructionControlFlag::Conditional;
          Boundary.Immediate = Op.Inputs[0].Offset;
        }
        for (size_t I = First; I < End; ++I) {
          Block.Ops[I].Addr = Address;
          Block.Ops[I].Seq = I - First;
        }
        Block.InstructionBoundaries.push_back(Boundary);
        Address += Boundary.Size;
        First = End;
      }
    }
    if (Mutation == 16)
      for (auto &Block : F.Blocks)
        for (auto &Boundary : Block.InstructionBoundaries)
          if (Boundary.Control == LowInstructionControl::Call)
            Boundary.Control = LowInstructionControl::ConditionalCall;
    size_t Budget = Mutation == 11 ? 0 : Mutation == 19 ? 1 : 10000;
    const auto Proof =
        proveLowSEHFrames(F, getTargetRegInfo(Arch::X64), Budget);
    const bool Expected =
        Mutation == 0 || Mutation == 8 || Mutation == 10 || Mutation == 18;
    ASSERT_EQ(Proof.Calls.size(), Expected ? 1u : 0u);
    if (!Expected) {
      EXPECT_TRUE(Proof.DependencyDigest.empty());
      continue;
    }
    EXPECT_EQ(Proof.Calls.begin()->second, -40);
    EXPECT_EQ(Proof.DependencyDigest, lowSEHFrameDependencyDigest(F));
    auto Changed = F;
    Changed.Blocks[0].Ops.push_back(MakeOp(NdOp::NOP, {}, {}));
    EXPECT_NE(Proof.DependencyDigest, lowSEHFrameDependencyDigest(Changed));
    Changed = F;
    Changed.Blocks[0].Succs.push_back(9876);
    EXPECT_NE(Proof.DependencyDigest, lowSEHFrameDependencyDigest(Changed));
    Changed = F;
    Changed.ModuleAnalysisRoots.insert(F.Entry + 0x100);
    EXPECT_NE(Proof.DependencyDigest, lowSEHFrameDependencyDigest(Changed));
  }
  // A Win64 receipt cannot seed another architecture's runtime frame.
  for (Arch Architecture : {Arch::X86, Arch::ARM, Arch::AArch64}) {
    size_t Budget = 10000;
    const auto Proof =
        proveLowSEHFrames(Make(), getTargetRegInfo(Architecture), Budget);
    EXPECT_TRUE(Proof.Calls.empty());
    EXPECT_TRUE(Proof.DependencyDigest.empty());
  }
}

TEST(CFGBuilderCoverage,
     LocalUnwindInsideCheckedSEHHandlerCarriesTheParentFrame) {
  constexpr va_t Entry = 0x140001000, Handler = Entry + 0x40;
  constexpr va_t Target = Entry + 0x80, Stub = Entry + 0x200;
  auto Make = [&](unsigned Mutation) {
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    Img.Base = Entry - 0x1000;
    Img.Entry = Entry;
    Segment Text;
    Text.Name = ".text";
    Text.VA = Entry;
    Text.Size = 0x201;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(Text.Size, 0xcc);
    auto Copy = [&](unsigned At, std::initializer_list<uint8_t> Bytes) {
      std::copy(Bytes.begin(), Bytes.end(), Text.Data.begin() + At);
    };
    auto Relative = [&](unsigned At, uint8_t Opcode, va_t To) {
      Text.Data[At] = Opcode;
      const uint32_t Bits = static_cast<uint32_t>(To - (Entry + At + 5));
      for (unsigned I = 0; I != 4; ++I)
        Text.Data[At + 1 + I] = uint8_t(Bits >> (I * 8));
    };
    Copy(0, {0x48, 0x83, 0xec, 0x28}); // sub rsp,40
    Copy(4, {0x90});
    Relative(5, 0xe9, Mutation == 18 ? Handler : Entry + 0xa0);
    unsigned At = 0x40;
    if (Mutation == 5) {
      Copy(At, {0x89, 0xe1, 0x90});
      At += 3;
    } // ecx=esp
    else if (Mutation == 6) {
      Copy(At, {0x48, 0x8d, 0x4c, 0x24, 8});
      At += 5;
    } else if (Mutation == 8) {
      Copy(At, {0x48, 0x8b, 0x4c, 0x24, 32});
      At += 5;
    } else {
      Copy(At, {0x48, 0x89, 0xe1});
      At += 3;
    } // mov rcx,rsp
    Copy(At, {0x48, 0x8d, 0x15});
    const uint32_t Disp = static_cast<uint32_t>(Target - (Entry + At + 7));
    for (unsigned I = 0; I != 4; ++I)
      Text.Data[At + 3 + I] = uint8_t(Disp >> (8 * I));
    At += 7;
    Relative(At, 0xe8, Stub);
    At += 5;
    Relative(At, 0xe9, Entry + 0xa0);
    Copy(0x80, {0x90});
    Relative(0x81, 0xe9, Entry + 0xa0);
    Copy(0xa0, {0x48, 0x83, 0xc4, 0x28, 0xc3});
    Relative(0xc0, 0xe9, Entry + 0xa0);
    Copy(0x200, {0xc3});
    if (Mutation == 4) {
      Copy(4, {0x48, 0x83, 0xec, 8});
      Relative(8, 0xe9, Entry + 0xa0);
    }
    if (Mutation == 24)
      Relative(0xc0, 0xe9, Entry + 4);
    if (Mutation == 23)
      for (unsigned I = 1; I != 40; ++I)
        Relative(0xc0 + I * 8, 0xe9, Entry + 0xa0);
    Img.Segments.push_back(std::move(Text));
    Img.Symbols.push_back(
        Symbol::makeFunc(Entry, Mutation == 23 ? 0x200 : 0xe0));
    Import Runtime;
    Runtime.Name = "_local_unwind";
    Runtime.Module = Mutation == 9 ? "untrusted.dll" : "VCRUNTIME140.dll";
    Img.Imports.push_back(std::move(Runtime));
    EXPECT_TRUE(Img.recordImportStub(Stub, 0));
    ExceptionFunction EH;
    EH.CodeRange = {Entry, Entry + (Mutation == 23 ? 0x200 : 0xe0)};
    EH.Encoding = ExceptionEncoding::X64UnwindV1;
    EH.UnwindVersion = 1;
    EH.UnwindFlags = 1;
    EH.PrologueSize = 4;
    EH.Personality = ExceptionPersonality::CSpecificHandler;
    UnwindOperation Alloc;
    Alloc.Kind = UnwindOperationKind::AllocateSmall;
    Alloc.CodeOffset = 4;
    Alloc.StackOffset = Mutation == 1 ? 48 : 40;
    EH.UnwindOperations.push_back(Alloc);
    EH.SEH.emplace();
    SEHScopeRecord Scope;
    Scope.Kind = SEHScopeKind::CatchAll;
    Scope.GuardedRange = {Entry + 4, Entry + (Mutation == 4 ? 8 : 5)};
    Scope.HandlerVA = Handler;
    EH.SEH->Scopes.push_back(Scope);
    if (Mutation == 25) {
      auto FinallyScope = Scope;
      FinallyScope.Kind = SEHScopeKind::Finally;
      EH.SEH->Scopes.push_back(FinallyScope);
    }
    Scope.GuardedRange = {Target, Target + 1};
    Scope.HandlerVA = Entry + 0xc0;
    if (Mutation == 24) {
      Scope.Kind = SEHScopeKind::Finally;
      Scope.GuardedRange = {Entry + 4, Entry + 5};
    }
    EH.SEH->Scopes.push_back(Scope);
    // Many handlers share one immutable CFG under a small fixed budget.
    if (Mutation == 23) {
      Scope.GuardedRange = {Entry + 4, Entry + 5};
      for (unsigned I = 1; I != 40; ++I) {
        Scope.HandlerVA = Entry + 0xc0 + I * 8;
        EH.SEH->Scopes.push_back(Scope);
      }
    }
    // Unrelated cold scopes must not pay for a whole-function scan.
    if (Mutation == 22) {
      Scope.GuardedRange = {Entry + 0xb0, Entry + 0xb1};
      for (unsigned I = 0; I != 2048; ++I)
        EH.SEH->Scopes.push_back(Scope);
    }
    if (Mutation == 7)
      EH.ParseStatus = ExceptionParseStatus::Partial;
    Img.ExceptionMetadata.Functions.push_back(std::move(EH));
    Img.ExceptionMetadata.rebuildIndex();
    if (Mutation == 11) {
      Segment Data;
      Data.VA = Entry + 0x300;
      Data.Size = 8;
      Data.Name = ".data";
      Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      for (unsigned I = 0; I != 8; ++I)
        Data.Data.push_back(uint8_t(Target >> (I * 8)));
      Img.CodePtrRelocSlots.insert(Data.VA);
      Img.Segments.push_back(std::move(Data));
    }
    return Img;
  };
  for (unsigned Mutation = 0; Mutation != 26; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Img = Make(Mutation);
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::X64));
    std::set<va_t> Entries{Entry, Stub};
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    auto Low = Builder.build(Img, Dec, Entry, "handler_frame");
    auto H = llvm::find_if(
        Low.Blocks, [&](const LowBlock &B) { return B.StartAddr == Handler; });
    ASSERT_NE(H, Low.Blocks.end());
    ASSERT_FALSE(H->ExceptionalPreds.empty());
    if (Mutation == 2)
      Low.OrdinaryModuleAnalysisRoots.insert(Handler);
    if (Mutation == 3) {
      H->ExceptionalPreds.clear();
      for (auto &B : Low.Blocks)
        std::erase_if(B.ExceptionalSuccs,
                      [&](const auto &E) { return E.TargetVA == Handler; });
    }
    if (Mutation == 12)
      Low.TruncatedPathAddresses.push_back(Entry + 1);
    if (Mutation == 13)
      Low.OrdinaryModuleAnalysisRoots.insert(Entry + 4);
    if (Mutation == 16) {
      for (auto &E : H->ExceptionalPreds)
        E.Kind = ExceptionalEdgeKind::SEHFinally;
      for (auto &B : Low.Blocks)
        for (auto &E : B.ExceptionalSuccs)
          if (E.TargetVA == Handler)
            E.Kind = ExceptionalEdgeKind::SEHFinally;
    }
    if (Mutation == 17) {
      for (auto &E : H->ExceptionalPreds)
        ++E.ExplicitContext.RegionIndex;
      for (auto &B : Low.Blocks)
        for (auto &E : B.ExceptionalSuccs)
          if (E.TargetVA == Handler)
            ++E.ExplicitContext.RegionIndex;
    }
    if (Mutation == 19)
      H->ExceptionalPreds.front().BlockId = H->Id;
    if (Mutation == 20)
      for (auto &B : Low.Blocks)
        std::erase_if(B.ExceptionalSuccs,
                      [&](const auto &E) { return E.TargetVA == Handler; });
    if (Mutation == 21)
      Low.Blocks.front().InstructionBoundaries.clear();
    if (Mutation == 24 || Mutation == 25) {
      size_t FrameWork = limits::kMaxSEHEstablisherFrameWork;
      auto ParentFrame = proveLowSEHEstablisherFrame(
          Low, Handler, getTargetRegInfo(Arch::X64), false, FrameWork);
      EXPECT_FALSE(bool(ParentFrame));
      if (!ParentFrame)
        llvm::consumeError(ParentFrame.takeError());
      EXPECT_THROW(
          LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF),
          std::exception);
    }
    if (Mutation == 22) {
      size_t FrameWork = 4096;
      auto ParentFrame = proveLowSEHEstablisherFrame(
          Low, Handler, getTargetRegInfo(Arch::X64), false, FrameWork);
      ASSERT_TRUE(bool(ParentFrame)) << llvm::toString(ParentFrame.takeError());
      EXPECT_EQ(ParentFrame->FrameBytes, 40u);
    }
    size_t Work = Mutation == 14   ? 0
                  : Mutation == 15 ? 1
                  : Mutation == 23 ? 16384
                                   : limits::kMaxSEHEstablisherFrameWork;
    auto Proof = proveLowSEHFrames(Low, getTargetRegInfo(Arch::X64), Work);
    const bool FrameValid = Mutation == 0 || Mutation == 9 || Mutation == 10 ||
                            Mutation == 11 || Mutation == 18 ||
                            Mutation == 22 || Mutation == 23;
    if (FrameValid) {
      ASSERT_EQ(Proof.Calls.size(), 1u);
      EXPECT_EQ(Proof.Calls.begin()->second, -40);
    } else {
      EXPECT_TRUE(Proof.Calls.empty());
      continue;
    }
    ASSERT_TRUE(llvm::is_contained(Low.CodeRefTargets, Target));

    if (Mutation == 0) {
      for (unsigned Edit = 0; Edit != 9; ++Edit) {
        SCOPED_TRACE(Edit);
        auto Changed = Low;
        auto &EH = *Changed.ExceptionMetadata;
        if (Edit == 0)
          EH.UnwindOperations.front().StackOffset += 8;
        if (Edit == 1)
          ++EH.SEH->Scopes.front().GuardedRange.End;
        if (Edit == 2)
          EH.FrameRegister = 5;
        if (Edit == 3)
          ++EH.PrologueSize;
        if (Edit == 4)
          EH.ParseStatus = ExceptionParseStatus::Partial;
        auto *Block = Changed.blockFor(Handler);
        auto &Edge = Block->ExceptionalPreds.front();
        if (Edit == 5)
          ++Edge.TargetVA;
        if (Edit == 6)
          Edge.Kind = ExceptionalEdgeKind::SEHFinally;
        if (Edit == 7)
          ++Edge.ExplicitContext.RegionIndex;
        if (Edit == 8)
          Edge.SourceVA = Entry + 4;
        EXPECT_NE(Proof.DependencyDigest, lowSEHFrameDependencyDigest(Changed));
      }
    }
    auto Evidence =
        pipeline_detail::collectWindowsEHContinuationRootsForTesting(
            Img, {Low}, Entries, std::nullopt, Mutation != 10);
    if (Mutation == 9 || Mutation == 10 || Mutation == 11) {
      EXPECT_TRUE(Evidence.LocalUnwindsByOwner.empty());
      continue;
    }
    ASSERT_TRUE(Evidence.AnalysisComplete);
    ASSERT_EQ(Evidence.LocalUnwindsByOwner[Entry].size(), 1u);
    Low.SEHLocalUnwindContinuations = Evidence.LocalUnwindsByOwner[Entry];
    auto ChangedScope = Low;
    ++ChangedScope.ExceptionMetadata->SEH->Scopes.front().GuardedRange.End;
    EXPECT_THROW(LowToMedConverter().convert(ChangedScope, Arch::X64,
                                             BinaryFormat::COFF),
                 std::exception);
    EXPECT_NO_THROW({
      auto Med =
          LowToMedConverter().convert(Low, Arch::X64, BinaryFormat::COFF);
      EXPECT_TRUE(verifyMedFunc(Med, "handler-frame"));
    });
  }
}
