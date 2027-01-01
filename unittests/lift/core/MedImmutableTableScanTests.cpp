//===- MedImmutableTableScanTests.cpp - Immutable table scan semantics ===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/med/MedConstantPropagation.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
#include <string>
#include <tuple>

using namespace neverd;
namespace {
MedVar var(int Id, uint16_t Width) {
  MedVar V;
  V.Id = Id;
  V.Size = Width;
  V.SSAVer = 1;
  return V;
}
MedOp op(NdOp Code, MedVar Out, std::initializer_list<MedVar> Inputs) {
  MedOp O;
  O.Opcode = Code;
  O.Output = Out;
  for (const auto &V : Inputs)
    O.addInput(V);
  return O;
}
BinaryImage table(unsigned Width, unsigned Count, bool Terminated = true) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Width == 8 ? Arch::X64 : Arch::X86;
  Image.Bits = Width == 8 ? Bitness::Bits64 : Bitness::Bits32;
  Segment S;
  S.Name = ".rdata";
  S.VA = 0x5000;
  S.Size = S.FileSz = (Count + 2) * Width;
  S.Flags = SegmentFlags::Readable;
  S.Data.assign(S.Size, 0);
  for (unsigned I = 0; I < Width; ++I)
    S.Data[I] = 0xff;
  for (unsigned I = 1; I <= Count + !Terminated; ++I)
    S.Data[I * Width] = 42;
  Image.Segments.push_back(S);
  Section Section;
  Section.Name = S.Name;
  Section.VA = S.VA;
  Section.Size = S.Size;
  Section.FileSz = S.FileSz;
  Section.Flags = S.Flags;
  Image.Sections.push_back(Section);
  return Image;
}
MedFunc scan(unsigned Width) {
  MedFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(3);
  for (unsigned I = 0; I < 3; ++I) {
    F.Blocks[I].Id = I;
    F.Blocks[I].StartAddr = 0x1000 + I * 16;
    F.Blocks[I].EndAddr = 0x1010 + I * 16;
  }
  F.Blocks[0].Succs = {1};
  auto &Loop = F.Blocks[1];
  Loop.Preds = {0, 1};
  Loop.Succs = {2, 1};
  Loop.Phis.push_back(
      {var(1, 4),
       {{0, MedVar::makeConst(0, 4, ConstantAddressProvenance::Scalar)},
        {1, var(2, 4)}}});
  Loop.Ops = {
      op(NdOp::INT_ADD, var(2, 4), {var(1, 4), MedVar::makeConst(1, 4)}),
      op(NdOp::INT_ZEXT, var(3, Width), {var(2, 4)}),
      op(NdOp::INT_MULT, var(4, Width),
         {var(3, Width), MedVar::makeConst(Width, Width)}),
      op(NdOp::INT_ADD, var(5, Width),
         {MedVar::makeConst(0x5000, Width,
                            ConstantAddressProvenance::DataAddress, 0x5000),
          var(4, Width)}),
      op(NdOp::LOAD, var(6, Width), {var(5, Width)}),
      op(NdOp::INT_NOTEQUAL, var(7, 1),
         {var(6, Width), MedVar::makeConst(0, Width)}),
      op(NdOp::COND_BR, {}, {MedVar::makeConst(0x1010, Width), var(7, 1)})};
  F.Blocks[2].Preds = {1};
  F.Blocks[2].Ops = {op(NdOp::RETURN, {}, {var(1, 4)})};
  return F;
}

TEST(MedImmutableTableScans, ARMCodeLiteralNeedsOneAbsoluteDataFixup) {
  constexpr va_t Slot = 0x6000, Target = 0x5004;
  auto Image = table(4, 4);
  Image.Arch = Arch::ARM;
  Image.Mode = InstructionMode::Thumb;
  Segment Text;
  Text.VA = Slot;
  Text.Size = Text.FileSz = 4;
  Text.Data = {4, 0x50, 0, 0};
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Image.Segments.push_back(Text);
  Image.addSection(".text", Slot, Text.Size, Text.Flags).FileSz = Text.Size;
  Image.DataAddressRelocOperands[Slot] = {Target, Target, 4, 0x5000};
  auto read = [&]() {
    MedFunc F;
    F.Blocks.resize(1);
    F.Blocks.front().Id = 0;
    F.Blocks.front().Ops = {
        op(NdOp::LOAD, var(1, 4), {MedVar::makeConst(Slot, 4)})};
    foldImmutableTableScans(F, Image);
    return F.Blocks.front().Ops.front();
  };
  EXPECT_EQ(read().Opcode, NdOp::LOAD);
  Image.BaseRelocations.push_back({Slot, llvm::COFF::IMAGE_REL_BASED_HIGHLOW});
  const auto Load = read();
  ASSERT_EQ(Load.Opcode, NdOp::COPY);
  EXPECT_EQ(Load.Inputs[0].ConstVal, Target);
  EXPECT_EQ(Load.Inputs[0].Provenance, ConstantAddressProvenance::DataAddress);
  EXPECT_EQ(Load.Inputs[0].AddressOwnerVA, 0x5000u);
  Image.BaseRelocations.push_back(Image.BaseRelocations.front());
  EXPECT_EQ(read().Opcode, NdOp::LOAD);
  Image.BaseRelocations.pop_back();
  Image.DataAddressRelocOperands[Slot + 1] = {Target, Target, 4, 0x5000};
  EXPECT_EQ(read().Opcode, NdOp::LOAD);
  Image.DataAddressRelocOperands.erase(Slot + 1);
  Image.Segments.back().Data[0]++;
  EXPECT_EQ(read().Opcode, NdOp::LOAD);
}

TEST(MedImmutableTableScans, ARMPCPlusDisplacementNamesReadOnlyData) {
  for (bool Thumb : {false, true}) {
    SCOPED_TRACE(Thumb);
    auto Image = table(4, 4);
    Image.Arch = Arch::ARM;
    Image.Mode = Thumb ? InstructionMode::Thumb : InstructionMode::ARM;
    Image.Format = BinaryFormat::ELF;
    constexpr va_t At = 0x10000, Target = 0x5004;
    Segment Text;
    Text.VA = At;
    Text.Size = Text.FileSz = 16;
    Text.Data.resize(Text.Size);
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Image.Segments.push_back(Text);
    Image.addSection(".text", At, Text.Size, Text.Flags).FileSz = Text.Size;
    Image.ARMCodeModeEntries[At] = Image.Mode;
    const uint32_t PC = At + (Thumb ? 4 : 8);
    auto evaluate = [&](uint32_t Base, ConstantAddressProvenance Role) {
      auto Address = MedVar::makeConst(Base, 4, Role);
      auto Offset = MedVar::makeConst(uint32_t(Target - Base), 4,
                                      ConstantAddressProvenance::Scalar);
      if (Thumb)
        std::swap(Address, Offset);
      MedFunc F;
      F.Blocks.resize(1);
      F.Blocks.front().Id = 0;
      auto &Add = F.Blocks.front().Ops.emplace_back(
          op(NdOp::INT_ADD, var(1, 4), {Address, Offset}));
      Add.Addr = At;
      foldImmutableTableScans(F, Image);
      return Add;
    };
    const auto Folded = evaluate(PC, ConstantAddressProvenance::Address);
    ASSERT_EQ(Folded.Opcode, NdOp::COPY);
    EXPECT_EQ(Folded.Inputs[0].ConstVal, Target);
    EXPECT_EQ(Folded.Inputs[0].Provenance,
              ConstantAddressProvenance::DataAddress);
    EXPECT_EQ(evaluate(PC + 4, ConstantAddressProvenance::Address).Opcode,
              NdOp::INT_ADD);
    EXPECT_EQ(evaluate(PC, ConstantAddressProvenance::CodeAddress).Opcode,
              NdOp::INT_ADD);
  }
}

TEST(MedImmutableTableScans, FoldsScalarReadsAmongImmutableInstructionBytes) {
  for (unsigned Width : {4u, 8u}) {
    for (bool WritableSection : {false, true}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(WritableSection);
      // 32-bit Mach-O has no immutable code reads to compare with.
      if (WritableSection && Width != 8)
        continue;
      auto Image = table(Width, 4);
      Image.Segments[0].Flags =
          Image.Segments[0].Flags | SegmentFlags::Executable;
      Image.Sections[0].Flags =
          Image.Sections[0].Flags | SegmentFlags::Executable;
      // Outside PE, runtime mapping permissions own immutability: a section
      // attribute alone cannot make bytes writable inside a read-only mapping.
      if (WritableSection) {
        Image.Format = BinaryFormat::MachO;
        Image.Sections[0].Flags =
            Image.Sections[0].Flags | SegmentFlags::Writable;
      }
      MedFunc F;
      F.Blocks.resize(1);
      F.Blocks[0].Id = 0;
      F.Blocks[0].Ops = {
          op(NdOp::LOAD, var(1, 4), {MedVar::makeConst(0x5000 + Width, Width)}),
          op(NdOp::INT_ADD, var(2, 4), {var(1, 4), MedVar::makeConst(6, 4)}),
          op(NdOp::LOAD, var(3, 4), {var(8, Width)}),
          op(NdOp::INT_XOR, var(4, 4), {var(2, 4), var(3, 4)})};
      ASSERT_TRUE(foldImmutableTableScans(F, Image));
      const auto &Folded = F.Blocks[0].Ops[1];
      EXPECT_EQ(Folded.Opcode, NdOp::COPY);
      EXPECT_EQ(Folded.Inputs[0].ConstVal, 48u);
      EXPECT_EQ(Folded.Inputs[0].Provenance, ConstantAddressProvenance::Scalar);
      // A remaining runtime memory input is not guessed from the image.
      EXPECT_EQ(F.Blocks[0].Ops[2].Opcode, NdOp::LOAD);
      EXPECT_EQ(F.Blocks[0].Ops[3].Opcode, NdOp::INT_XOR);
    }
  }
}

TEST(MedImmutableTableScans, PESectionsSupplyTheirMappingsWritePermission) {
  for (unsigned Width : {4u, 8u}) {
    auto Image = table(Width, 4);
    Image.Sections[0].Flags = Image.Sections[0].Flags | SegmentFlags::Writable;
    MedFunc F;
    F.Blocks.resize(1);
    F.Blocks[0].Id = 0;
    F.Blocks[0].Ops = {
        op(NdOp::LOAD, var(1, 4), {MedVar::makeConst(0x5000 + Width, Width)})};
    EXPECT_FALSE(foldImmutableTableScans(F, Image));
    EXPECT_EQ(F.Blocks[0].Ops[0].Opcode, NdOp::LOAD);
  }
}

TEST(MedImmutableTableScans, CodeScalarReadsRetainStorageAndEffectGuards) {
  for (unsigned Mutation = 0; Mutation < 9; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Image = table(8, 4);
    Image.Segments[0].Flags =
        Image.Segments[0].Flags | SegmentFlags::Executable;
    Image.Sections[0].Flags =
        Image.Sections[0].Flags | SegmentFlags::Executable;
    MedFunc F;
    F.Blocks.resize(1);
    F.Blocks[0].Id = 0;
    F.Blocks[0].Ops = {
        op(NdOp::LOAD, var(1, 8), {MedVar::makeConst(0x5008, 8)})};
    switch (Mutation) {
    case 0:
      Image.Segments[0].Flags =
          Image.Segments[0].Flags | SegmentFlags::Writable;
      break;
    case 1:
      Image.Segments[0].Flags =
          Image.Segments[0].Flags | SegmentFlags::Writable;
      Image.Sections[0].Flags =
          Image.Sections[0].Flags | SegmentFlags::Writable;
      break;
    case 2:
      Image.Sections[0].Flags = SegmentFlags::Executable;
      break;
    case 3:
      Image.Sections.push_back(Image.Sections[0]);
      break;
    case 4:
      Image.Sections[0].FileSz = 12;
      break;
    case 5:
      Image.CodePtrRelocSlots.insert(0x500c);
      break;
    case 6:
      F.Blocks[0].Ops[0].MemoryOrdering = NdMemoryOrdering::Acquire;
      break;
    case 7:
      Image.IsRelocatable = true;
      break;
    case 8:
      // Executable bytes that happen to hold a mapped address are not a
      // certificate authorizing a relocatable pointer or a scalar fallback.
      Image.Segments[0].Data[8] = 0x10;
      Image.Segments[0].Data[9] = 0x50;
      break;
    }
    EXPECT_FALSE(foldImmutableTableScans(F, Image));
    EXPECT_EQ(F.Blocks[0].Ops[0].Opcode, NdOp::LOAD);
  }
}

TEST(MedImmutableTableScans, EvaluatesSentinelCountAtItsExactExit) {
  for (unsigned Width : {4u, 8u})
    for (unsigned Count : {0u, 1u, 4u, 128u}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Count);
      auto Image = table(Width, Count);
      auto F = scan(Width);
      ASSERT_TRUE(foldImmutableTableScans(F, Image));
      EXPECT_TRUE(F.Blocks[1].Phis.empty());
      EXPECT_EQ(F.Blocks[1].Succs, std::vector<int>{2});
      ASSERT_FALSE(F.Blocks[1].Ops.empty());
      const auto &CountCopy = F.Blocks[1].Ops.front();
      EXPECT_EQ(CountCopy.Output, var(1, 4));
      EXPECT_EQ(CountCopy.Inputs[0].ConstVal, Count);
      EXPECT_EQ(CountCopy.Inputs[0].Provenance,
                ConstantAddressProvenance::Scalar);
      EXPECT_FALSE(foldImmutableTableScans(F, Image));
    }
}

TEST(MedImmutableTableScans, ScanCountsPropagateThroughInvariantPhiInputs) {
  for (unsigned Width : {4u, 8u}) {
    auto Image = table(Width, 4);
    auto F = scan(Width);
    F.Blocks[2].Phis.push_back({var(10, 4), {{1, var(1, 4)}}});
    F.Blocks[2].Succs = {3};
    F.Blocks[2].Ops = {
        op(NdOp::BRANCH, {}, {MedVar::makeConst(0x1030, Width)})};
    MedBlock Next;
    Next.Id = 3;
    Next.StartAddr = 0x1030;
    Next.EndAddr = 0x1040;
    Next.Preds = {2};
    Next.Phis.push_back({var(11, 4), {{2, var(10, 4)}}});
    Next.Ops = {op(NdOp::RETURN, {}, {var(11, 4)})};
    F.Blocks.push_back(std::move(Next));
    ASSERT_TRUE(foldImmutableTableScans(F, Image));
    const MedVar &Count = F.Blocks[3].Phis[0].Args[0].second;
    ASSERT_TRUE(Count.isConst());
    EXPECT_EQ(Count.ConstVal, 4u);
    EXPECT_EQ(Count.Provenance, ConstantAddressProvenance::Scalar);
    EXPECT_FALSE(foldImmutableTableScans(F, Image));
  }
}

TEST(MedImmutableTableScans,
     RefusesMutableIncompleteAndIndependentlyEnteredScans) {
  for (unsigned Case = 0; Case < 11; ++Case) {
    SCOPED_TRACE(Case);
    auto Image = table(8, Case == 6 ? 4097 : 4, Case != 0);
    auto F = scan(8);
    if (Case == 1)
      Image.Segments[0].Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    if (Case == 2)
      Image.Sections[0].FileSz = 8;
    if (Case == 3)
      F.ModuleAnalysisRoots.insert(0x1010);
    if (Case == 4)
      Image.CodeRefTargets.insert(0x1010);
    if (Case == 5)
      F.Blocks[1].Ops[4].MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
    if (Case == 7)
      F.Blocks[1].Phis[0].Args[0].second = var(100, 4);
    if (Case == 8)
      F.ModuleAnalysisRoots.insert(0x1014);
    if (Case == 9)
      Image.CodeRefTargets.insert(0x1014);
    if (Case == 10)
      F.Entry = 0x1010;
    foldImmutableTableScans(F, Image);
    EXPECT_EQ(F.Blocks[1].Phis.size(), 1u);
    EXPECT_EQ(F.Blocks[1].Succs, (std::vector<int>{2, 1}));
  }
}

TEST(MedImmutableTableScans, AConstantPhiArmCanBeTheOnlyLiteralSource) {
  auto Image = table(8, 1);
  MedFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(2);
  auto &Entry = F.Blocks[0];
  Entry.Id = 0;
  Entry.StartAddr = F.Entry;
  Entry.Succs = {1};
  auto &Exit = F.Blocks[1];
  Exit.Id = 1;
  Exit.StartAddr = 0x1010;
  Exit.Preds = {0};
  const auto One = MedVar::makeConst(1, 4, ConstantAddressProvenance::Scalar);
  Exit.Phis.push_back({var(1, 4), {{0, One}}});
  Exit.Ops = {op(NdOp::INT_ADD, var(2, 4), {var(1, 4), One})};

  ASSERT_TRUE(foldImmutableTableScans(F, Image));
  ASSERT_EQ(Exit.Ops.front().Opcode, NdOp::COPY);
  EXPECT_EQ(Exit.Ops.front().Inputs[0].ConstVal, 2u);
}

TEST(MedImmutableTableScans, ScalarFoldingKeepsTheOperationWidth) {
  auto Image = table(8, 1);
  MedFunc F;
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  auto C = [](uint64_t V, unsigned Width) {
    return MedVar::makeConst(V, Width, ConstantAddressProvenance::Scalar);
  };
  F.Blocks[0].Ops = {op(NdOp::INT_ADD, var(1, 8), {C(255, 1), C(1, 1)}),
                     op(NdOp::INT_SUB, var(2, 8), {C(0, 1), C(1, 1)}),
                     op(NdOp::INT_MULT, var(3, 8), {C(255, 1), C(255, 1)}),
                     op(NdOp::INT_SLESS, var(4, 1), {C(255, 1), C(1, 8)}),
                     op(NdOp::INT_SLESS, var(5, 1), {C(255, 1), C(1, 1)}),
                     op(NdOp::INT_LEFT, var(6, 8), {C(128, 1), C(1, 1)}),
                     op(NdOp::INT_LEFT, var(7, 8), {C(1, 1), C(8, 8)})};
  ASSERT_TRUE(foldImmutableTableScans(F, Image));
  const uint64_t Expected[] = {0, 255, 1, 0, 1, 0, 256};
  for (unsigned I = 0; I < std::size(Expected); ++I) {
    SCOPED_TRACE(I);
    EXPECT_EQ(F.Blocks[0].Ops[I].Opcode, NdOp::COPY);
    EXPECT_EQ(F.Blocks[0].Ops[I].Inputs[0].ConstVal, Expected[I]);
  }
}

TEST(MedImmutableTableScans, RetainsRelocatableArithmeticAndComparisons) {
  auto Image = table(8, 1);
  MedFunc F;
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  auto Unknown = MedVar::makeConst(0x5000, 8);
  auto Scalar = MedVar::makeConst(0x5000, 8, ConstantAddressProvenance::Scalar);
  auto Address =
      MedVar::makeConst(0x5000, 8, ConstantAddressProvenance::DataAddress);
  auto OtherAddress = Address;
  OtherAddress.ConstVal += 8;
  F.Blocks[0].Ops = {
      op(NdOp::INT_EQUAL, var(1, 1), {Unknown, Scalar}),
      op(NdOp::INT_ADD, var(2, 8), {Unknown, MedVar::makeConst(8, 8)}),
      op(NdOp::INT_EQUAL, var(3, 1), {Address, OtherAddress})};
  EXPECT_FALSE(foldImmutableTableScans(F, Image));
  EXPECT_EQ(F.Blocks[0].Ops[0].Opcode, NdOp::INT_EQUAL);
  EXPECT_EQ(F.Blocks[0].Ops[1].Opcode, NdOp::INT_ADD);
  EXPECT_EQ(F.Blocks[0].Ops[2].Opcode, NdOp::INT_EQUAL);
}

TEST(MedImmutableTableScans, OnePastAddressKeepsItsOriginalOwner) {
  auto Image = table(8, 1);
  auto Next = Image.Segments[0];
  Next.VA += Next.Size;
  Image.Segments.push_back(Next);
  auto NextSection = Image.Sections[0];
  NextSection.VA = Next.VA;
  Image.Sections.push_back(NextSection);
  auto End = MedVar::makeConst(Next.VA, 8,
                               ConstantAddressProvenance::DataAddress, 0x5000);
  MedFunc F;
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  F.Blocks[0].Ops = {
      op(NdOp::INT_SUB, var(1, 8), {End, MedVar::makeConst(8, 8)}),
      op(NdOp::INT_ADD, var(2, 8), {End, MedVar::makeConst(8, 8)}),
      op(NdOp::LOAD, var(3, 8), {End})};
  ASSERT_TRUE(foldImmutableTableScans(F, Image));
  const auto &Previous = F.Blocks[0].Ops[0];
  EXPECT_EQ(Previous.Opcode, NdOp::COPY);
  EXPECT_EQ(Previous.Inputs[0].ConstVal, Next.VA - 8);
  EXPECT_EQ(Previous.Inputs[0].AddressOwnerVA, 0x5000u);
  EXPECT_EQ(F.Blocks[0].Ops[1].Opcode, NdOp::INT_ADD);
  EXPECT_EQ(F.Blocks[0].Ops[2].Opcode, NdOp::LOAD);
}

class MedImmutableTableScanMatrix
    : public testing::TestWithParam<std::tuple<Arch, BinaryFormat>> {
protected:
  unsigned width() const {
    const auto A = std::get<0>(GetParam());
    return A == Arch::X86 || A == Arch::ARM ? 4 : 8;
  }
  BinaryImage image(unsigned Count = 4) const {
    auto I = table(width(), Count);
    I.Arch = std::get<0>(GetParam());
    I.Format = std::get<1>(GetParam());
    return I;
  }
};

TEST_P(MedImmutableTableScanMatrix, SentinelCountsShareOneStorageContract) {
  for (unsigned Count : {0u, 1u, 4u, 128u}) {
    SCOPED_TRACE(Count);
    auto Image = image(Count);
    auto F = scan(width());
    ASSERT_TRUE(foldImmutableTableScans(F, Image));
    EXPECT_TRUE(F.Blocks[1].Phis.empty());
    ASSERT_EQ(F.Blocks[1].Succs, std::vector<int>{2});
    EXPECT_EQ(F.Blocks[1].Ops.front().Inputs[0].ConstVal, Count);
    EXPECT_FALSE(foldImmutableTableScans(F, Image));
  }
}

TEST_P(MedImmutableTableScanMatrix, RetainsUnprovedStorageAndEntryStates) {
  for (unsigned Mutation = 0; Mutation < 15; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Image = image();
    auto F = scan(width());
    switch (Mutation) {
    case 0:
      Image.Segments[0].Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      break;
    case 1:
      Image.Sections[0].FileSz = width();
      break;
    case 2:
      Image.Sections.push_back(Image.Sections[0]);
      break;
    case 3:
      F.ModuleAnalysisRoots.insert(0x1014);
      break;
    case 4:
      Image.CodeRefTargets.insert(0x1014);
      break;
    case 5:
      F.Blocks[1].Ops[4].MemoryOrdering = NdMemoryOrdering::Acquire;
      break;
    case 6:
      Image.IsRelocatable = true;
      break;
    case 7:
      F.SkippedSSA = true;
      break;
    case 8:
      F.Blocks[1].Phis[0].ExceptionalEntry = var(20, 4);
      break;
    case 9:
      F.Blocks[0].Succs.clear();
      break;
    case 10:
      F.Blocks[1].Phis[0].Args[1].first = 0;
      break;
    case 11:
      F.Blocks[1].Phis[0].Args[1].second.Size = 1;
      break;
    case 12:
      Image.Arch = Arch::Unknown;
      break;
    case 13:
      Image.Bits = width() == 4 ? Bitness::Bits64 : Bitness::Bits32;
      break;
    case 14: {
      // A retained source-call proof owns the original value graph, even
      // when the call is outside the otherwise evaluable loop.
      auto Call = op(NdOp::CALL, {}, {MedVar::makeConst(0x2000, width())});
      Call.SourceCallHint = std::make_shared<SourceCallTypeHint>();
      F.Blocks[2].Ops.insert(F.Blocks[2].Ops.begin(), std::move(Call));
      break;
    }
    }
    foldImmutableTableScans(F, Image);
    EXPECT_EQ(F.Blocks[1].Phis.size(), 1u);
    EXPECT_EQ(F.Blocks[1].Succs, (std::vector<int>{2, 1}));
  }
}

TEST_P(MedImmutableTableScanMatrix, AddressArithmeticUsesTheTargetWidth) {
  auto Image = image();
  MedFunc F;
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  auto Base = MedVar::makeConst(0x5000 + width(), width(),
                                ConstantAddressProvenance::DataAddress, 0x5000);
  auto Negative =
      MedVar::makeConst(width() == 4 ? uint32_t(-width()) : -uint64_t(width()),
                        width(), ConstantAddressProvenance::Scalar);
  F.Blocks[0].Ops = {op(NdOp::INT_ADD, var(1, width()), {Base, Negative})};
  ASSERT_TRUE(foldImmutableTableScans(F, Image));
  const auto &Result = F.Blocks[0].Ops[0];
  ASSERT_EQ(Result.Opcode, NdOp::COPY);
  EXPECT_EQ(Result.Inputs[0].ConstVal, 0x5000u);
  EXPECT_EQ(Result.Inputs[0].AddressOwnerVA, 0x5000u);
}

TEST_P(MedImmutableTableScanMatrix,
       SentinelScansKeepWideAddressCarriersAndCommutedOffsets) {
  for (bool Reverse : {false, true})
    for (bool NarrowAgain : {false, true}) {
      SCOPED_TRACE(Reverse);
      SCOPED_TRACE(NarrowAgain);
      auto Image = image();
      auto F = scan(width());
      auto &Ops = F.Blocks[1].Ops;
      if (Reverse)
        std::swap(Ops[3].Inputs[0], Ops[3].Inputs[1]);
      Ops.insert(Ops.begin() + 4,
                 op(NdOp::INT_ZEXT, var(8, 8), {var(5, width())}));
      Ops[5].Inputs[0] = var(8, 8);
      if (NarrowAgain) {
        Ops.insert(Ops.begin() + 5, op(NdOp::SUBBYTES, var(9, width()),
                                       {var(8, 8), MedVar::makeConst(0, 4)}));
        Ops[6].Inputs[0] = var(9, width());
      }
      ASSERT_TRUE(foldImmutableTableScans(F, Image));
      EXPECT_TRUE(F.Blocks[1].Phis.empty());
      EXPECT_EQ(F.Blocks[1].Succs, std::vector<int>{2});
      const auto &Count = F.Blocks[1].Ops.front();
      ASSERT_EQ(Count.Opcode, NdOp::COPY);
      EXPECT_EQ(Count.Inputs[0].ConstVal, 4u);
      EXPECT_EQ(Count.Inputs[0].Provenance, ConstantAddressProvenance::Scalar);
    }
}

TEST_P(MedImmutableTableScanMatrix, NarrowTagsCannotProvePointerIdentity) {
  auto Image = image();
  MedFunc F;
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  auto Narrow = MedVar::makeConst(
      0x5000, 1, ConstantAddressProvenance::DataAddress, 0x5000);
  F.Blocks[0].Ops = {
      op(NdOp::INT_EQUAL, var(1, 1), {Narrow, MedVar::makeConst(0, 1)}),
      op(NdOp::LOAD, var(2, width()), {Narrow})};
  EXPECT_FALSE(foldImmutableTableScans(F, Image));
  EXPECT_EQ(F.Blocks[0].Ops[0].Opcode, NdOp::INT_EQUAL);
  EXPECT_EQ(F.Blocks[0].Ops[1].Opcode, NdOp::LOAD);
}

TEST_P(MedImmutableTableScanMatrix, UnmarkedPointerBitsKeepTheirLoad) {
  auto Image = image();
  for (unsigned I = 0; I < width(); ++I)
    Image.Segments[0].Data[I] = (uint64_t{0x5000} >> (I * 8)) & 0xff;
  MedFunc F;
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  F.Blocks[0].Ops = {
      op(NdOp::LOAD, var(1, width()),
         {MedVar::makeConst(0x5000, width(),
                            ConstantAddressProvenance::DataAddress, 0x5000)})};
  EXPECT_FALSE(foldImmutableTableScans(F, Image));
  EXPECT_EQ(F.Blocks[0].Ops[0].Opcode, NdOp::LOAD);
}

TEST_P(MedImmutableTableScanMatrix,
       EveryPhiNeedsTheCompleteCurrentPredecessors) {
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    for (unsigned Mutation = 0; Mutation < 6; ++Mutation) {
      SCOPED_TRACE(Mutation);
      auto Image = image();
      MedFunc F;
      F.Entry = 0x1000;
      F.Blocks.resize(4);
      for (unsigned I = 0; I < 4; ++I) {
        F.Blocks[I].Id = I;
        F.Blocks[I].StartAddr = 0x1000 + I * 16;
        F.Blocks[I].EndAddr = 0x1010 + I * 16;
      }
      F.Blocks[0].Succs = {1, 2};
      F.Blocks[1].Preds = F.Blocks[2].Preds = {0};
      F.Blocks[1].Succs = F.Blocks[2].Succs = {3};
      auto &Join = F.Blocks[3];
      Join.Preds = {1, 2};
      const auto Three =
          MedVar::makeConst(3, width(), ConstantAddressProvenance::Scalar);
      Join.Phis = {{var(1, width()), {{1, Three}, {2, Three}}}};
      Join.Ops = {op(NdOp::INT_ADD, var(2, width()),
                     {var(1, width()), MedVar::makeConst(1, width())})};
      switch (Mutation) {
      case 1:
        Join.Phis[0].Args[1].first = 1;
        break;
      case 2:
        Join.Preds = {1, 1};
        break;
      case 3:
        F.Blocks[2].Succs.clear();
        break;
      case 4:
        Join.Phis[0].Args[1].second.Size = 1;
        break;
      case 5:
        F.Blocks[1].Id = F.Blocks[2].Id;
        break;
      }
      if (Reverse) {
        std::reverse(Join.Preds.begin(), Join.Preds.end());
        std::reverse(Join.Phis[0].Args.begin(), Join.Phis[0].Args.end());
        std::swap(F.Blocks[1], F.Blocks[2]);
      }
      EXPECT_EQ(foldImmutableTableScans(F, Image), Mutation == 0);
      EXPECT_EQ(Join.Ops[0].Opcode, Mutation == 0 ? NdOp::COPY : NdOp::INT_ADD);
    }
  }
}

TEST(MedImmutableTableScans, DynamicChainLeavesRoomForAnIndependentConstant) {
  auto Image = table(8, 1);
  MedFunc F;
  F.Blocks.resize(1);
  F.Blocks.front().Id = 0;
  auto &Ops = F.Blocks.front().Ops;
  const auto One = MedVar::makeConst(1, 4, ConstantAddressProvenance::Scalar);

  // Every prefix depends on the same live input. Walking back to it for
  // each use used up the evaluation budget before the unrelated sum.
  constexpr int Length = 4096;
  for (int I = 1; I <= Length; ++I)
    Ops.push_back(op(NdOp::INT_ADD, var(I, 4), {var(I - 1, 4), One}));
  Ops.push_back(op(NdOp::INT_ADD, var(Length + 1, 4), {One, One}));

  ASSERT_TRUE(foldImmutableTableScans(F, Image));
  for (int I = 0; I < Length; ++I) {
    ASSERT_EQ(Ops[I].Opcode, NdOp::INT_ADD);
    ASSERT_EQ(Ops[I].Inputs[0], var(I, 4));
  }
  ASSERT_EQ(Ops.back().Opcode, NdOp::COPY);
  ASSERT_TRUE(Ops.back().Inputs[0].isConst());
  EXPECT_EQ(Ops.back().Inputs[0].ConstVal, 2u);
}

TEST(MedImmutableTableScans, DefinitionInventorySharesTheEvaluationBudget) {
  auto Image = table(8, 1);
  MedFunc F;
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  for (int I = 0; I < 70000; ++I)
    F.Blocks[0].Ops.push_back(
        op(NdOp::COPY, var(I, 8), {MedVar::makeConst(3, 8)}));
  F.Blocks[0].Ops.push_back(op(NdOp::INT_ADD, var(70000, 8),
                               {var(69999, 8), MedVar::makeConst(1, 8)}));
  EXPECT_FALSE(foldImmutableTableScans(F, Image));
  EXPECT_EQ(F.Blocks[0].Ops.back().Opcode, NdOp::INT_ADD);
}

INSTANTIATE_TEST_SUITE_P(
    NativeImages, MedImmutableTableScanMatrix,
    testing::Combine(testing::Values(Arch::X86, Arch::X64, Arch::ARM,
                                     Arch::AArch64),
                     testing::Values(BinaryFormat::COFF, BinaryFormat::ELF,
                                     BinaryFormat::MachO)),
    [](const testing::TestParamInfo<MedImmutableTableScanMatrix::ParamType>
           &Info) {
      const auto Architecture = std::get<0>(Info.param);
      const auto Format = std::get<1>(Info.param);
      const char *A = Architecture == Arch::X86   ? "X86"
                      : Architecture == Arch::X64 ? "X64"
                      : Architecture == Arch::ARM ? "ARM"
                                                  : "AArch64";
      const char *F = Format == BinaryFormat::COFF  ? "PE"
                      : Format == BinaryFormat::ELF ? "ELF"
                                                    : "MachO";
      return std::string(A) + F;
    });
} // namespace
