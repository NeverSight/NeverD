//===- MedConstantPropagationTests.cpp - Stable MedIR value propagation ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file Checks SSA value identity, widths, and bounded propagation.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedConstantPropagation.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedMsvcThrowInfo.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/ELF.h"

#include <algorithm>
#include <initializer_list>
#include <limits>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

using namespace neverd;
namespace {
MedVar variable(int Id, uint16_t Size = 8) {
  MedVar Value;
  Value.Id = Id;
  Value.SSAVer = 1;
  Value.Size = Size;
  return Value;
}
MedOp operation(NdOp Opcode, MedVar Output, std::vector<MedVar> Inputs) {
  MedOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  for (const auto &Input : Inputs)
    Op.addInput(Input);
  return Op;
}

TEST(MedConstantPropagation, SelfComparisonNeedsOneStableObservation) {
  for (auto Kind : {MedVar::Reg, MedVar::Temp, MedVar::Param, MedVar::Const})
    for (uint16_t Width : {1, 2, 4, 8}) {
      auto A = Kind == MedVar::Const ? MedVar::makeConst(19, Width)
                                     : variable(7, Width);
      A.Kind = Kind;
      for (NdOp Opcode :
           {NdOp::INT_EQUAL, NdOp::INT_LESSEQUAL, NdOp::INT_SLESSEQUAL})
        EXPECT_EQ(selfComparisonConstant(Opcode, A, A), true);
      for (NdOp Opcode : {NdOp::INT_NOTEQUAL, NdOp::INT_LESS, NdOp::INT_SLESS,
                          NdOp::INT_SBOR})
        EXPECT_EQ(selfComparisonConstant(Opcode, A, A), false);
      for (NdOp Opcode :
           {NdOp::INT_CARRY, NdOp::INT_SOVF, NdOp::INT_AND, NdOp::FLOAT_EQUAL})
        EXPECT_FALSE(selfComparisonConstant(Opcode, A, A));
    }

  const auto A = variable(7);
  for (unsigned Mutation = 0; Mutation < 6; ++Mutation) {
    auto Left = A;
    auto Right = A;
    switch (Mutation) {
    case 0:
      Left.Kind = Right.Kind = MedVar::Unspecified;
      break;
    case 1:
      Left.Id = Right.Id = -1;
      break;
    case 2:
      ++Right.SSAVer;
      break;
    case 3:
      Right.Kind = MedVar::Reg;
      Left.Kind = MedVar::Temp;
      break;
    case 4:
      Right.Size = 4;
      break;
    case 5:
      Left.Size = Right.Size = 0;
      break;
    }
    EXPECT_FALSE(selfComparisonConstant(NdOp::INT_EQUAL, Left, Right));
    EXPECT_FALSE(selfComparisonConstant(NdOp::INT_SBOR, Left, Right));
  }
}

MedFunc loop(MedVar Seed) {
  MedFunc Func;
  Func.Blocks.resize(4);
  for (int I = 0; I < 4; ++I)
    Func.Blocks[I].Id = I;
  auto &Entry = Func.Blocks[0];
  Entry.Succs = {1};
  Entry.Ops.push_back(operation(NdOp::COPY, variable(1, Seed.Size), {Seed}));
  auto &Header = Func.Blocks[1];
  Header.Preds = {0, 2};
  Header.Succs = {2, 3};
  Header.Phis.push_back(
      {variable(2, Seed.Size),
       {{0, variable(1, Seed.Size)}, {2, variable(3, Seed.Size)}}});
  auto &Backedge = Func.Blocks[2];
  Backedge.Preds = {1};
  Backedge.Succs = {1};
  Backedge.Ops.push_back(
      operation(NdOp::COPY, variable(3, Seed.Size), {variable(2, Seed.Size)}));
  auto &Exit = Func.Blocks[3];
  Exit.Preds = {1};
  Exit.Ops.push_back(operation(NdOp::RETURN, {}, {variable(2, Seed.Size)}));
  return Func;
}
MedBlock &block(MedFunc &Func, int Id) {
  return *std::find_if(Func.Blocks.begin(), Func.Blocks.end(),
                       [&](const auto &Block) { return Block.Id == Id; });
}
const MedVar &result(MedFunc &Func) {
  return block(Func, 3).Ops.back().Inputs[0];
}

TEST(MedConstantPropagation,
     SeededCyclesConvergeIndependentlyOfTraversalOrder) {
  for (uint16_t Size : {1, 2, 4, 8})
    for (bool ReverseBlocks : {false, true})
      for (bool ReverseArguments : {false, true}) {
        const auto Seed = MedVar::makeConst(73, Size);
        auto Func = loop(Seed);
        if (ReverseBlocks)
          std::reverse(Func.Blocks.begin(), Func.Blocks.end());
        auto &Arguments = block(Func, 1).Phis.front().Args;
        if (ReverseArguments)
          std::reverse(Arguments.begin(), Arguments.end());
        ASSERT_TRUE(propagateInvariantConstants(Func));
        EXPECT_EQ(result(Func), Seed);
        EXPECT_FALSE(propagateInvariantConstants(Func));
      }
}

TEST(MedConstantPropagation, ThrowInfoNeedsOneCompletePointer) {
  const auto Address =
      MedVar::makeConst(0x402A70, 4, ConstantAddressProvenance::DataAddress);
  auto Func = loop(Address);
  MedCallInfo Call;
  Call.Args = {variable(4, 4), variable(2, 4)};
  const auto Descriptor = [&] {
    return MsvcThrowInfoAddresses(Func, 4).address(Call);
  };
  EXPECT_EQ(Descriptor(), Address.ConstVal);
  EXPECT_FALSE(Call.Args[1].isConst());
  EXPECT_FALSE(MsvcThrowInfoAddresses(Func, 8).address(Call));
  auto &Phi = block(Func, 1).Phis.front();
  Phi.ExceptionalEntry = variable(5, 4);
  EXPECT_FALSE(Descriptor());
  Phi.ExceptionalEntry.reset();
  Phi.Args.back().second = MedVar::makeConst(0x402A3C, 4);
  EXPECT_FALSE(Descriptor());
  Call.Args[1] = Address;
  EXPECT_EQ(Descriptor(), Address.ConstVal);
  Call.Args[1].Provenance = ConstantAddressProvenance::AddressFragment;
  EXPECT_FALSE(Descriptor());
  Call.Args[1] = MedVar::makeConst(0, 4);
  EXPECT_FALSE(Descriptor());
  Call.Args.pop_back();
  EXPECT_FALSE(Descriptor());
}

TEST(MedConstantPropagation, LoopPhiCanSupplyTheOnlyLiteral) {
  const auto Seed = MedVar::makeConst(
      0x123000, 8, ConstantAddressProvenance::DataAddress, 0x120000);
  for (bool HasLiteral : {false, true}) {
    auto Func = loop(Seed);
    block(Func, 0).Ops.clear();
    block(Func, 1).Phis.front().Args.front().second =
        HasLiteral ? Seed : variable(9);
    EXPECT_EQ(propagateInvariantConstants(Func), HasLiteral);
    EXPECT_EQ(result(Func), HasLiteral ? Seed : variable(2));
  }
}

TEST(MedConstantPropagation, UnknownAndUnseededArmsInvalidateProvisionalFacts) {
  for (bool ReverseBlocks : {false, true}) {
    auto Func = loop(MedVar::makeConst(73, 8));
    auto &Backedge = block(Func, 2);
    // A separate, unseeded cycle feeds an otherwise seeded merge. Pending
    // values cannot be treated as irrelevant alternatives to the known seed.
    Backedge.Ops = {operation(NdOp::COPY, variable(3), {variable(4)}),
                    operation(NdOp::COPY, variable(4), {variable(3)})};
    if (ReverseBlocks)
      std::reverse(Func.Blocks.begin(), Func.Blocks.end());
    propagateInvariantConstants(Func);
    EXPECT_FALSE(result(Func).isConst());
  }
  for (auto Opcode : {NdOp::COPY, NdOp::LOAD, NdOp::CALL, NdOp::INT_ADD}) {
    auto Func = loop(variable(9));
    auto &Seed = block(Func, 0).Ops.front();
    Seed.Opcode = Opcode;
    if (Opcode != NdOp::COPY)
      Seed.Inputs[0] = MedVar::makeConst(73, 8);
    if (Opcode == NdOp::INT_ADD)
      Seed.addInput(MedVar::makeConst(0, 8));
    propagateInvariantConstants(Func);
    EXPECT_FALSE(result(Func).isConst());
    EXPECT_EQ(Seed.Opcode, Opcode);
  }
}

TEST(MedConstantPropagation, EqualBitsRetainWidthProvenanceAndOwnerIdentity) {
  const auto Seed = MedVar::makeConst(
      0x123000, 8, ConstantAddressProvenance::DataAddress, 0x120000);
  auto Control = loop(Seed);
  ASSERT_TRUE(propagateInvariantConstants(Control));
  EXPECT_EQ(result(Control), Seed);
  for (unsigned Mutation = 0; Mutation < 4; ++Mutation) {
    auto Func = loop(Seed);
    auto Alternative = Seed;
    if (Mutation == 0)
      Alternative.ConstVal += 8;
    else if (Mutation == 1)
      Alternative.Provenance = ConstantAddressProvenance::Scalar;
    else if (Mutation == 2)
      Alternative.AddressOwnerVA += 8;
    else
      Alternative.Size = 4;
    block(Func, 2).Ops.front().Inputs[0] = Alternative;
    propagateInvariantConstants(Func);
    EXPECT_FALSE(result(Func).isConst()) << Mutation;
  }
}

TEST(MedConstantPropagation,
     IncompleteEdgesAndDuplicateDefinitionsSupplyNoFacts) {
  for (unsigned Mutation = 0; Mutation < 5; ++Mutation) {
    auto Func = loop(MedVar::makeConst(73, 8));
    auto &Header = block(Func, 1);
    if (Mutation == 0)
      Header.Phis.front().Args.pop_back();
    else if (Mutation == 1)
      Header.Phis.front().Args.back().first = 0;
    else if (Mutation == 2)
      Header.Preds.pop_back();
    else if (Mutation == 3)
      block(Func, 0).Ops.push_back(
          operation(NdOp::COPY, variable(1), {MedVar::makeConst(91, 8)}));
    else
      block(Func, 2).Ops.front().MemoryOrdering = NdMemoryOrdering::Acquire;
    propagateInvariantConstants(Func);
    EXPECT_FALSE(result(Func).isConst()) << Mutation;
  }
  auto Func = loop(MedVar::makeConst(73, 8));
  block(Func, 0).Succs.push_back(99);
  EXPECT_FALSE(propagateInvariantConstants(Func));
  EXPECT_FALSE(result(Func).isConst());
}

TEST(MedConstantPropagation, PhiInputsRequireOneArgumentPerIncomingEdge) {
  for (int Count : {1, 2, 4, 5, 17})
    for (bool Reverse : {false, true})
      for (unsigned Mutation = 0; Mutation != 10; ++Mutation) {
        SCOPED_TRACE(Count);
        SCOPED_TRACE(Reverse);
        SCOPED_TRACE(Mutation);
        MedBlock Block;
        PhiNode Phi;
        Phi.Output = variable(1);
        std::set<int> Incoming;
        for (int I = 0; I != Count; ++I) {
          const int Pred = std::numeric_limits<int>::max() - I;
          Block.Preds.push_back(Pred);
          Phi.Args.emplace_back(Pred, MedVar::makeConst(73, 8));
          Incoming.insert(Pred);
        }
        if (Reverse)
          std::reverse(Phi.Args.begin(), Phi.Args.end());
        switch (Mutation) {
        case 0:
          break;
        case 1:
          Block.Preds.back() = Count == 1 ? -1 : Block.Preds.front();
          break;
        case 2:
          Phi.Args.back().first = Count == 1 ? -1 : Phi.Args.front().first;
          break;
        case 3:
          Phi.Args.pop_back();
          break;
        case 4:
          Phi.Args.push_back(Phi.Args.front());
          break;
        case 5:
          Phi.Args.back().second.Size = 4;
          break;
        case 6:
          Phi.Output.Size = 0;
          break;
        case 7:
          Phi.ExceptionalEntry = variable(2);
          break;
        case 8:
          Block.Preds.clear();
          break;
        case 9:
          Incoming.erase(Incoming.begin());
          Incoming.insert(-1);
          break;
        }
        EXPECT_EQ(hasCompleteOrdinaryPhiInputs(Block, Phi, Incoming),
                  Mutation == 0);
      }
}

TEST(MedConstantPropagation, CompletePredecessorsDoNotCompleteAnotherPhi) {
  for (bool Reverse : {false, true}) {
    auto Func = loop(MedVar::makeConst(73, 8));
    auto &Header = block(Func, 1);
    auto Incomplete = Header.Phis.front();
    Incomplete.Output = variable(10);
    Incomplete.Args.pop_back();
    Header.Phis.push_back(Incomplete);
    if (Reverse)
      std::reverse(Header.Phis.begin(), Header.Phis.end());
    auto &Exit = block(Func, 3);
    Exit.Ops.insert(Exit.Ops.begin(), operation(NdOp::INT_ADD, variable(11),
                                                {variable(10), variable(2)}));
    ASSERT_TRUE(propagateInvariantConstants(Func));
    EXPECT_EQ(Exit.Ops.front().Inputs[0], variable(10));
    EXPECT_EQ(Exit.Ops.front().Inputs[1].ConstVal, 73U);
    EXPECT_TRUE(Exit.Ops.front().Inputs[1].isConst());
    EXPECT_EQ(result(Func), MedVar::makeConst(73, 8));
  }
}

TEST(MedConstantPropagation, EffectsAndOperandRolesSurviveConstantTransport) {
  auto Func = loop(MedVar::makeConst(73, 8));
  auto &Exit = block(Func, 3);
  Exit.Ops.insert(Exit.Ops.begin(),
                  operation(NdOp::STORE, {}, {variable(2), variable(9)}));
  Exit.Ops.insert(Exit.Ops.begin(),
                  operation(NdOp::CALL, variable(5), {variable(2)}));
  Exit.Ops.insert(Exit.Ops.begin(),
                  operation(NdOp::INT_ADD, variable(6),
                            {variable(2), MedVar::makeConst(1, 8)}));
  ASSERT_TRUE(propagateInvariantConstants(Func));
  ASSERT_EQ(Exit.Ops.size(), 4U);
  EXPECT_EQ(Exit.Ops[0].Inputs[0].Provenance,
            ConstantAddressProvenance::Scalar);
  EXPECT_EQ(Exit.Ops[1].Opcode, NdOp::CALL);
  EXPECT_EQ(Exit.Ops[1].Inputs[0].Provenance,
            ConstantAddressProvenance::Unknown);
  EXPECT_EQ(Exit.Ops[2].Opcode, NdOp::STORE);
  EXPECT_EQ(Exit.Ops[2].Inputs[0].Provenance,
            ConstantAddressProvenance::Unknown);
  EXPECT_EQ(Exit.Ops[2].Inputs[1], variable(9));
}

TEST(MedConstantPropagation, IndirectCallValuesCannotBecomeStorageAddresses) {
  for (auto Provenance :
       {ConstantAddressProvenance::Unknown, ConstantAddressProvenance::Scalar,
        ConstantAddressProvenance::CodeAddress}) {
    SCOPED_TRACE(unsigned(Provenance));
    const auto Value = MedVar::makeConst(0x2000, 8, Provenance);
    auto Func = loop(Value);
    auto &Exit = block(Func, 3);
    Exit.Ops = {
        operation(NdOp::INDIR_CALL, variable(5), {variable(2), variable(2)}),
        operation(NdOp::INDIR_CALL, variable(6), {Value, variable(2)}),
        operation(NdOp::CALL, variable(7), {variable(2), variable(2)}),
        operation(NdOp::RETURN, {}, {variable(7)})};
    ASSERT_TRUE(propagateInvariantConstants(Func));
    EXPECT_EQ(Exit.Ops[0].Inputs[0], variable(2));
    EXPECT_EQ(Exit.Ops[0].Inputs[1], Value);
    EXPECT_EQ(Exit.Ops[1].Inputs[0], Value);
    EXPECT_EQ(Exit.Ops[1].Inputs[1], Value);
    EXPECT_EQ(Exit.Ops[2].Inputs[0], Value);
    EXPECT_EQ(Exit.Ops[2].Inputs[1], Value);
    EXPECT_FALSE(propagateInvariantConstants(Func));
  }
}

TEST(MedConstantPropagation, CallValueRoleSurvivesLowConversionAndCopyFolding) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(::testing::Message()
                   << unsigned(Architecture) << ':' << unsigned(Format));
      const auto &TRI = getTargetRegInfo(Architecture);
      const auto Target = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "indirect_call_value";
      Low.Blocks.resize(2);
      for (unsigned I = 0; I != Low.Blocks.size(); ++I) {
        auto &Block = Low.Blocks[I];
        Block.Id = I;
        Block.StartAddr = Low.Entry + I * 0x10;
        Block.EndAddr = Block.StartAddr + 0x10;
      }
      Low.Blocks[0].Succs = {1};
      Low.Blocks[1].Preds = {0};
      const auto Add = [&](unsigned Block, NdOp Opcode, NdVar Output,
                           std::initializer_list<NdVar> Inputs) {
        LowOp Op;
        Op.Opcode = Opcode;
        Op.Output = Output;
        Op.Addr = Low.Blocks[Block].StartAddr;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        Low.Blocks[Block].Ops.push_back(Op);
      };
      Add(0, NdOp::COPY, Target, {NdVar::cst(0x2000, TRI.PointerSize)});
      Add(0, NdOp::BRANCH, {}, {NdVar::cst(0x1010, TRI.PointerSize)});
      Add(1, NdOp::INDIR_CALL, Target, {Target});
      Add(1, NdOp::RETURN, {}, {Target});
      const auto Med = LowToMedConverter().convert(Low, Architecture, Format);
      ASSERT_TRUE(verifyMedFunc(Med, "indirect-call-value"));
      unsigned Calls = 0;
      for (const auto &Block : Med.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::INDIR_CALL) {
            ++Calls;
            ASSERT_GE(Op.NumInputs, 1U);
            EXPECT_FALSE(Op.Inputs[0].isConst());
          }
      EXPECT_EQ(Calls, 1U);
    }
}

/// The operation that forms \p Address, past the copies of it.
const MedOp *sumOf(const MedFunc &Func, MedVar Address) {
  for (unsigned Copies = 0; Copies < 4; ++Copies) {
    const MedOp *Found = nullptr;
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops)
        if (!Address.isConst() && Op.Output == Address)
          Found = &Op;
    if (!Found || Found->Opcode != NdOp::COPY || Found->Inputs[0].isConst())
      return Found;
    Address = Found->Inputs[0];
  }
  return nullptr;
}

TEST(MedConstantPropagation, AReadOnlyDistanceFromTheImageBaseNamesData) {
  constexpr va_t Base = 0x140000000;
  constexpr va_t Slot = Base + 0x2000, Data = Base + 0x3000;
  enum class Way {
    Direct,
    Reversed,
    ZeroFill,
    Arm64,
    Writable,
    Truncated,
    Fixup,
    Ambiguous,
    AmbiguousTarget,
    Code,
    Dispatch,
    PartialDispatch,
    OtherBase,
    ScalarBase,
    CodeBase,
    OwnedBase,
    ScalarSlot,
    OwnedSlot,
    SignedDistance,
    ComputedSlot,
    ComputedChoice,
    Choice,
    RelocatedChoice,
    DispatchChoice,
    UnmappedChoice,
    NoHeaders,
    Unmapped,
  };
  for (Way How :
       {Way::Direct,         Way::Reversed,        Way::ZeroFill,
        Way::Arm64,          Way::Writable,        Way::Truncated,
        Way::Fixup,          Way::Ambiguous,       Way::AmbiguousTarget,
        Way::Code,           Way::Dispatch,        Way::PartialDispatch,
        Way::OtherBase,      Way::ScalarBase,      Way::CodeBase,
        Way::OwnedBase,      Way::ScalarSlot,      Way::OwnedSlot,
        Way::SignedDistance, Way::ComputedSlot,    Way::ComputedChoice,
        Way::Choice,         Way::RelocatedChoice, Way::DispatchChoice,
        Way::UnmappedChoice, Way::NoHeaders,       Way::Unmapped}) {
    SCOPED_TRACE(static_cast<int>(How));
    BinaryImage Image;
    Image.Arch = How == Way::Arm64 ? Arch::AArch64 : Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    Image.Base = Base;
    Image.PEHeaderBytes = How == Way::NoHeaders ? 0 : 0x400;
    Segment Table;
    Table.VA = Slot;
    Table.Flags = SegmentFlags::Readable;
    if (How == Way::Writable)
      Table.Flags = Table.Flags | SegmentFlags::Writable;
    Table.Size = Table.FileSz = 4;
    Table.Data = {0x14, 0x30, 0, 0};
    const bool Chooses = How == Way::Choice || How == Way::ComputedChoice ||
                         How == Way::RelocatedChoice ||
                         How == Way::DispatchChoice ||
                         How == Way::UnmappedChoice;
    if (Chooses) {
      Table.Size = Table.FileSz = 8;
      Table.Data.insert(Table.Data.end(), {4, 0x30, 0, 0});
      if (How == Way::UnmappedChoice)
        Table.Data[5] = 0x40;
      if (How == Way::RelocatedChoice)
        Image.DataPtrRelocSlots.insert(Slot + 4);
    }
    if (How == Way::Truncated)
      --Table.FileSz;
    Image.Segments.push_back(Table);
    if (How == Way::Ambiguous)
      Image.Segments.push_back(Table);
    if (How == Way::Fixup)
      Image.DataPtrRelocSlots.insert(Slot + 2);
    Segment Target;
    Target.VA = Data;
    Target.Flags =
        SegmentFlags::Readable |
        (How == Way::Code ? SegmentFlags::Executable : SegmentFlags::Writable);
    Target.Size = Target.FileSz = 0x20;
    if (How == Way::ZeroFill)
      Target.FileSz = 0;
    Target.Data.resize(Target.Size);
    if (How == Way::AmbiguousTarget)
      Image.Segments.push_back(Target);
    if (How != Way::Unmapped)
      Image.Segments.push_back(std::move(Target));
    for (const auto &S : Image.Segments) {
      Section Part;
      Part.VA = S.VA;
      Part.Size = S.Size;
      Part.FileSz = S.FileSz;
      Part.Flags = S.Flags;
      Image.Sections.push_back(std::move(Part));
    }
    LowFunc Low;
    Low.Entry = Base + 0x1000;
    Low.Blocks.resize(1);
    auto &Block = Low.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Low.Entry;
    Block.EndAddr = Low.Entry + 0x20;
    const auto Add = [&](NdOp Opcode, NdVar Output,
                         std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Output = Output;
      Op.Seq = static_cast<int>(Block.Ops.size());
      Op.Addr = Low.Entry + Op.Seq * 4;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Block.Ops.push_back(Op);
    };
    const auto Anchor =
        How == Way::ScalarBase ? NdVar::scalar(Base, 8)
        : How == Way::CodeBase ? NdVar::codeAddress(Base, 8)
        : How == Way::OwnedBase
            ? NdVar::dataAddress(Base, 8, Base)
            : NdVar::address(Base + (How == Way::OtherBase ? 1 : 0), 8);
    const auto Distance = NdVar::tmp(0x100, 4);
    const auto Wide = NdVar::tmp(0x108, 8);
    const auto Address = NdVar::tmp(0x110, 8);
    auto Source = How == Way::ScalarSlot  ? NdVar::scalar(Slot, 8)
                  : How == Way::OwnedSlot ? NdVar::dataAddress(Slot, 8, Data)
                                          : NdVar::address(Slot, 8);
    const auto Computed = [&](uint64_t Offset) {
      const auto Pointer = NdVar::tmp(0x120 + Offset * 2, 8);
      Add(NdOp::INT_ADD, Pointer,
          {NdVar::address(Base, 8), NdVar::scalar(Slot - Base + Offset, 8)});
      return Pointer;
    };
    if (How == Way::ComputedSlot)
      Source = Computed(0);
    if (Chooses) {
      const auto First = How == Way::ComputedChoice ? Computed(0) : Source;
      const auto Second = How == Way::ComputedChoice
                              ? Computed(4)
                              : NdVar::address(Slot + 4, 8);
      Source = NdVar::tmp(0x118, 8);
      Add(NdOp::SELECT, Source, {NdVar::reg(x86reg::RCX, 1), Second, First});
    }
    Add(NdOp::LOAD, Distance, {Source});
    Add(How == Way::SignedDistance ? NdOp::INT_SEXT : NdOp::INT_ZEXT, Wide,
        {Distance});
    Add(NdOp::INT_ADD, Address,
        {How == Way::Reversed ? Wide : Anchor,
         How == Way::Reversed ? Anchor : Wide});
    const auto Result =
        NdVar::reg(getTargetRegInfo(Image.Arch).IntReturnReg, 4);
    Add(NdOp::LOAD, Result, {Address});
    const auto ReadVA = Block.Ops.back().Addr;
    Add(NdOp::RETURN, {}, {Result});
    if (How == Way::Dispatch || How == Way::PartialDispatch ||
        How == Way::DispatchChoice) {
      JumpTable Dispatch;
      Dispatch.AnalysisOnly = true;
      Dispatch.InsnAddr = Low.Entry + 0x18;
      Dispatch.BaseAddr = How == Way::Dispatch ? Data : Slot + 2;
      if (How == Way::DispatchChoice)
        Dispatch.BaseAddr = Slot + 4;
      Dispatch.HasBaseAddr = true;
      Dispatch.EntrySize = Dispatch.EntryStride = 4;
      Dispatch.StorageRanges.push_back({Dispatch.BaseAddr, 4, 4, 8});
      Low.JumpTables.push_back(std::move(Dispatch));
    }
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto Med = Converter.convert(Low, Image.Arch, Image.Format);
    ASSERT_TRUE(verifyMedFunc(Med, "image-relative-read"));
    const MedOp *Read = nullptr;
    for (const auto &B : Med.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::LOAD && Op.Addr == ReadVA)
          Read = &Op;
    ASSERT_NE(Read, nullptr);
    auto Value = Read->Inputs[0];
    if (const MedOp *Sum = sumOf(Med, Value); Sum && Sum->Opcode == NdOp::COPY)
      Value = Sum->Inputs[0];
    if (How == Way::Direct || How == Way::ComputedSlot ||
        How == Way::Reversed || How == Way::ZeroFill || How == Way::Arm64) {
      EXPECT_TRUE(Value.isConst());
      EXPECT_EQ(Value.ConstVal, Data + 20);
      EXPECT_TRUE(isExactAddressProvenance(Value.Provenance));
      EXPECT_FALSE(isCodeAddressProvenance(Value.Provenance));
    } else if (Chooses) {
      const auto *Sum = sumOf(Med, Value);
      ASSERT_NE(Sum, nullptr);
      if (How == Way::Choice || How == Way::ComputedChoice) {
        ASSERT_EQ(Sum->Opcode, NdOp::SELECT);
        ASSERT_EQ(Sum->NumInputs, 3);
        EXPECT_FALSE(Sum->Inputs[0].isConst());
        EXPECT_EQ(Sum->Inputs[1].ConstVal, Data + 4);
        EXPECT_EQ(Sum->Inputs[2].ConstVal, Data + 20);
        for (unsigned I : {1, 2}) {
          EXPECT_TRUE(Sum->Inputs[I].isConst());
          EXPECT_TRUE(isExactAddressProvenance(Sum->Inputs[I].Provenance));
        }
      } else {
        EXPECT_EQ(Sum->Opcode, NdOp::INT_ADD);
      }
    } else if (How == Way::ScalarBase) {
      // Integer arithmetic may fold to the same bits. It cannot acquire
      // address provenance just because this number matches the image base.
      EXPECT_FALSE(Value.isConst() && isAddressProvenance(Value.Provenance));
    } else {
      EXPECT_FALSE(Value.isConst());
    }
  }
}

void addAnchorOp(LowBlock &Block, NdOp Opcode, NdVar Result,
                 std::initializer_list<NdVar> Inputs) {
  auto &Op = Block.Ops.emplace_back();
  Op.Opcode = Opcode;
  Op.Output = Result;
  Op.Seq = int(Block.Ops.size()) - 1;
  Op.Addr = Block.StartAddr + Op.Seq * 4;
  for (const auto &Value : Inputs)
    Op.addInput(Value);
}

TEST(MedConstantPropagation, OnlyTheDereferenceCanUseAnUnrelocatedWord) {
  constexpr va_t Slot = 0x404000;
  constexpr va_t Cell = Slot + 16;
  enum class Case {
    Load,
    Store,
    Unnamed,
    Relocatable,
    Rebased,
    Code,
    WrongOwner,
    Relocation,
    PreviousFixup,
    Patched,
    ChangedTarget,
    NoFileWord,
    CrossesObject,
    Beyond,
    Dispatch,
    DispatchTarget,
    ShortWord
  };
  for (auto C : {Case::Load, Case::Store, Case::Unnamed, Case::Relocatable,
                 Case::Rebased, Case::Code, Case::WrongOwner, Case::Relocation,
                 Case::Patched, Case::CrossesObject, Case::Beyond,
                 Case::Dispatch, Case::ShortWord, Case::ChangedTarget,
                 Case::PreviousFixup, Case::NoFileWord, Case::DispatchTarget}) {
    SCOPED_TRACE(int(C));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    Image.Base = 0x400000;
    Image.LoadsAtLinkAddress = C != Case::Rebased;
    Image.IsRelocatable = C == Case::Relocatable;
    Segment Data;
    Data.VA = Slot;
    Data.Size = Data.FileSz = 24;
    Data.Flags =
        SegmentFlags::Readable |
        (C == Case::Code ? SegmentFlags::Executable : SegmentFlags::Writable);
    Data.Data.resize(Data.Size);
    writePtr(Data.Data.data(), C == Case::Beyond ? Cell + 8 : Cell, true);
    Image.Segments.push_back(Data);
    Section Storage;
    Storage.VA = Slot;
    Storage.Size = Storage.FileSz = Data.Size;
    if (C == Case::NoFileWord)
      Storage.FileSz = 7;
    Storage.Name = ".data";
    Storage.Flags = Data.Flags;
    Storage.Type = llvm::ELF::SHT_PROGBITS;
    Image.Sections.push_back(Storage);
    if (C != Case::Unnamed) {
      Image.Symbols.push_back({"word", Slot, 8});
      Image.Symbols.push_back(
          {"object", Cell, C == Case::CrossesObject ? 2U : 4U});
    }
    if (C == Case::Relocation)
      Image.DataPtrRelocSlots.insert(Slot);
    if (C == Case::PreviousFixup)
      Image.CodePtrRelocSlots.insert(Slot - 7);
    if (C == Case::Patched)
      Image.BytePatchRanges.emplace_back(Slot + 7, 1);
    if (C == Case::ChangedTarget)
      Image.BytePatchRanges.emplace_back(Cell + 3, 1);

    LowFunc Low;
    Low.Entry = 0x401000;
    Low.Name = "access_through_word";
    auto &Block = Low.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = Low.Entry;
    Block.EndAddr = Low.Entry + 32;
    const auto Place =
        NdVar::dataAddress(Slot, 8, C == Case::WrongOwner ? Cell : Slot);
    const auto Raw = NdVar::reg(x86reg::RDX, 8);
    const auto Value = NdVar::reg(x86reg::RAX, 4);
    if (C == Case::ShortWord) {
      const auto Part = NdVar::tmp(0x100, 4);
      addAnchorOp(Block, NdOp::LOAD, Part, {Place});
      addAnchorOp(Block, NdOp::INT_ZEXT, Raw, {Part});
    } else
      addAnchorOp(Block, NdOp::LOAD, Raw, {Place});
    if (C == Case::Store)
      addAnchorOp(Block, NdOp::STORE, {}, {Raw, NdVar::scalar(7, 4)});
    else
      addAnchorOp(Block, NdOp::LOAD, Value, {Raw});
    // The integer observer must still see the unmodified slot bits.
    addAnchorOp(Block, NdOp::RETURN, {}, {Raw});
    if (C == Case::Dispatch || C == Case::DispatchTarget) {
      JumpTable Table;
      Table.InsnAddr = Low.Entry;
      Table.AnalysisOnly = true;
      Table.HasBaseAddr = true;
      Table.BaseAddr = C == Case::Dispatch ? Slot : Cell;
      Table.EntrySize = Table.EntryStride = 8;
      Table.StorageRanges.push_back({Table.BaseAddr, 8, 8, 1});
      Low.JumpTables.push_back(std::move(Table));
    }
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    auto Med = Converter.convert(Low, Image.Arch, Image.Format);
    ASSERT_TRUE(verifyMedFunc(Med, "unrelocated-word"));
    const bool Expected =
        C == Case::Load || C == Case::Store || C == Case::Unnamed;
    unsigned Selects = 0, Reads = 0, Returns = 0, Accesses = 0;
    for (const auto &B : Med.Blocks)
      for (const auto &Op : B.Ops) {
        if (Op.Opcode == NdOp::LOAD && Op.Inputs[0].isConst())
          ++Reads;
        if ((Op.Opcode == NdOp::LOAD && !Op.Inputs[0].isConst()) ||
            Op.Opcode == NdOp::STORE) {
          ++Accesses;
          const auto *Source = sumOf(Med, Op.Inputs[0]);
          ASSERT_NE(Source, nullptr);
          EXPECT_EQ(Source->Opcode == NdOp::SELECT, Expected);
        }
        if (Op.Opcode == NdOp::RETURN) {
          ++Returns;
          const auto *Source = sumOf(Med, Op.Inputs[0]);
          ASSERT_NE(Source, nullptr);
          EXPECT_NE(Source->Opcode, NdOp::SELECT);
        }
        if (Op.Opcode != NdOp::SELECT)
          continue;
        ++Selects;
        ASSERT_EQ(Op.NumInputs, 3);
        const auto *Compare = sumOf(Med, Op.Inputs[0]);
        ASSERT_NE(Compare, nullptr);
        ASSERT_EQ(Compare->Opcode, NdOp::INT_EQUAL);
        EXPECT_EQ(Compare->Inputs[0], Op.Inputs[2]);
        EXPECT_EQ(
            Compare->Inputs[1],
            MedVar::makeConst(Cell, 8, ConstantAddressProvenance::Scalar));
        EXPECT_EQ(Op.Inputs[1],
                  MedVar::makeConst(
                      Cell, 8, ConstantAddressProvenance::DataAddress, Slot));
      }
    EXPECT_EQ(Selects, unsigned(Expected));
    EXPECT_EQ(Reads, 1u);
    EXPECT_EQ(Accesses, 1u);
    EXPECT_EQ(Returns, 1u);
  }
}

TEST(MedConstantPropagation, FixedMIPSAccessRebasesOnlyTheMemoryOperand) {
  enum class Case {
    Plain,
    Swapped,
    Direct,
    Unbounded,
    Short,
    Movable,
    Code,
    Dispatch,
    Choice,
    PartialChoice,
    Wide,
    Copied,
    WrongUpper,
    MovableWord
  };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Case C : {Case::Plain, Case::Swapped, Case::Direct, Case::Unbounded,
                   Case::Short, Case::Movable, Case::Code, Case::Dispatch,
                   Case::Choice, Case::PartialChoice, Case::Wide, Case::Copied,
                   Case::WrongUpper, Case::MovableWord}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << '/' << int(C));
      const bool Single = C == Case::Wide || C == Case::Copied ||
                          C == Case::WrongUpper || C == Case::MovableWord;
      if (Single && !isMIPSN32(A))
        continue;
      const va_t Base = isMIPSN32(A) ? 0x80402040 : 0x402040;
      const auto Bits = isMIPSN32(A) && C != Case::WrongUpper
                            ? uint64_t(int64_t(int32_t(Base)))
                            : Base;
      BinaryImage Image;
      Image.Arch = A;
      Image.Bits = isMIPSN64(A) ? Bitness::Bits64 : Bitness::Bits32;
      Image.MIPS.emplace();
      Image.Format = BinaryFormat::ELF;
      Image.Base = 0x400000;
      Image.LoadsAtLinkAddress = C != Case::Movable && C != Case::MovableWord;
      Segment Data;
      Data.VA = Base;
      Data.Size = Data.FileSz = 20;
      Data.Data.resize(Data.Size);
      Data.Flags =
          SegmentFlags::Readable |
          (C == Case::Code ? SegmentFlags::Executable : SegmentFlags::Writable);
      Image.Segments.push_back(Data);
      Section Storage;
      Storage.Name = ".data";
      Storage.Type = llvm::ELF::SHT_PROGBITS;
      Storage.VA = Base;
      Storage.Flags = Data.Flags;
      Storage.Size = Storage.FileSz = Data.Size;
      Image.Sections.push_back(Storage);
      Image.Symbols.push_back({"values", Base, C == Case::Short ? 15u : 16u});
      Image.Symbols.push_back({"other", Base + 16, 4});

      LowFunc Low;
      Low.Name = "fixed_update";
      Low.Entry = 0x401000;
      auto &Block = Low.Blocks.emplace_back();
      Block.Id = 0;
      Block.StartAddr = Low.Entry;
      Block.EndAddr = Low.Entry + 0x40;
      const unsigned W = Image.getPointerSize();
      const unsigned G = isMIPS64(A) ? 8 : 4;
      const auto Arg = NdVar::reg(mipsreg::A0, G);
      const auto Raw = NdVar::tmp(0x100, G);
      const bool Choice = C == Case::Choice || C == Case::PartialChoice;
      if (Single)
        addAnchorOp(Block, NdOp::COPY, Raw, {NdVar::scalar(Bits, G)});
      else if (Choice) {
        const auto Test = NdVar::tmp(0x108, 1);
        addAnchorOp(Block, NdOp::INT_EQUAL, Test, {Arg, NdVar::scalar(0, G)});
        const auto Other = C == Case::Choice ? Bits + 16 : Bits + 17;
        addAnchorOp(Block, NdOp::SELECT, Raw,
                    {Test, NdVar::scalar(Bits, G), NdVar::scalar(Other, G)});
      } else {
        auto Count = NdVar::tmp(0x108, W);
        auto Bytes = NdVar::tmp(0x110, W);
        const auto Input = NdVar::reg(mipsreg::A0, W);
        addAnchorOp(Block, NdOp::INT_AND, Count, {Input, NdVar::scalar(3, W)});
        addAnchorOp(
            Block, NdOp::INT_LEFT, Bytes,
            {C == Case::Unbounded ? Input : Count, NdVar::scalar(2, W)});
        auto Sum = G == W ? Raw : NdVar::tmp(0x118, W);
        const auto Anchor = NdVar::scalar(Base, W);
        if (C == Case::Swapped)
          addAnchorOp(Block, NdOp::INT_ADD, Sum, {Bytes, Anchor});
        else
          addAnchorOp(Block, NdOp::INT_ADD, Sum, {Anchor, Bytes});
        if (W != G)
          addAnchorOp(Block, NdOp::INT_SEXT, Raw, {Sum});
      }
      auto Address = Raw;
      if (Single && C != Case::Copied)
        Address = NdVar::scalar(Bits, G);
      else if (!Single && C != Case::Direct) {
        Address = NdVar::tmp(0x120, G);
        addAnchorOp(Block, NdOp::INT_ADD, Address, {Raw, NdVar::scalar(0, G)});
      }
      const auto Read = NdVar::tmp(0x128, 4);
      addAnchorOp(Block, NdOp::LOAD, Read, {Address});
      addAnchorOp(Block, NdOp::STORE, {}, {Address, Read});
      addAnchorOp(Block, NdOp::RETURN, {}, {Raw});
      if (C == Case::Dispatch) {
        auto &Table = Low.JumpTables.emplace_back();
        Table.BaseAddr = Base + 8;
        Table.EntrySize = Table.EntryStride = 4;
        Table.StorageRanges.push_back({Table.BaseAddr, 4, 4, 1});
      }
      LowToMedConverter Converter;
      Converter.setBinaryImage(&Image);
      const auto Med = Converter.convert(Low, A, Image.Format);
      ASSERT_TRUE(verifyMedFunc(Med, "fixed-mips"));
      unsigned Accesses = 0, Returns = 0;
      for (const auto &B : Med.Blocks)
        for (const auto &Op : B.Ops) {
          if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE &&
              Op.Opcode != NdOp::RETURN)
            continue;
          const bool Return = Op.Opcode == NdOp::RETURN;
          if (Return)
            ++Returns;
          else
            ++Accesses;
          if (Single) {
            const auto &Operand = Op.Inputs[0];
            const auto *Copy = sumOf(Med, Operand);
            const auto &V =
                Copy && Copy->Opcode == NdOp::COPY ? Copy->Inputs[0] : Operand;
            ASSERT_TRUE(V.isConst());
            if (!Return && (C == Case::Wide || C == Case::Copied))
              EXPECT_EQ(V, MedVar::makeConst(
                               Base, W, ConstantAddressProvenance::DataAddress,
                               Base));
            else {
              EXPECT_EQ(V.ConstVal, Bits);
              EXPECT_FALSE(isAddressProvenance(V.Provenance));
            }
            continue;
          }
          const auto *Source = sumOf(Med, Op.Inputs[0]);
          if (Source && Source->Opcode == NdOp::INT_SEXT)
            Source = sumOf(Med, Source->Inputs[0]);
          ASSERT_TRUE(Source);
          const bool Expected =
              !Return && (C == Case::Plain || C == Case::Swapped ||
                          C == Case::Direct || C == Case::Choice);
          unsigned Based = 0;
          for (unsigned I = 0; I < Source->NumInputs; ++I) {
            const auto &V = Source->Inputs[I];
            if (!V.isConst() || !isDataAddressProvenance(V.Provenance))
              continue;
            EXPECT_EQ(V.AddressOwnerVA, Base);
            EXPECT_EQ(V.ConstVal, Choice && I == 2 ? Base + 16 : Base);
            ++Based;
          }
          EXPECT_EQ(Based, Expected ? (Choice ? 2u : 1u) : 0u);
        }
      EXPECT_EQ(Accesses, 2u);
      EXPECT_EQ(Returns, 1u);
    }
}

TEST(MedConstantPropagation, AnIndexedSectionAnchorNamesTheAccessedObject) {
  constexpr va_t Base = 0x402000, Array = Base + 4;
  enum class Case {
    Plain,
    Swapped,
    Shifted,
    Scalar,
    FixedScalar,
    DisplacedAddress,
    Code,
    Outside,
    Unbounded,
    OtherSection,
    Dispatch,
    LaterSlot,
    Straddle,
    Virtual,
    Object,
    MissingOwner,
    WrongOwner
  };
  for (Case C : {Case::Plain, Case::Swapped, Case::Shifted, Case::Scalar,
                 Case::FixedScalar, Case::DisplacedAddress, Case::Code,
                 Case::Outside, Case::Unbounded, Case::OtherSection,
                 Case::Dispatch, Case::LaterSlot, Case::Straddle, Case::Virtual,
                 Case::Object, Case::MissingOwner, Case::WrongOwner}) {
    SCOPED_TRACE(int(C));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    Image.Base = 0x400000;
    Image.IsRelocatable = C == Case::Object || C == Case::MissingOwner;
    Image.LoadsAtLinkAddress = C == Case::FixedScalar;
    Segment Data;
    Data.VA = Base;
    Data.Size = 24;
    Data.Flags =
        SegmentFlags::Readable |
        (C == Case::Code ? SegmentFlags::Executable : SegmentFlags::Writable);
    if (C != Case::Virtual)
      Data.Data.resize(Data.Size);
    Image.Segments.push_back(Data);
    Section Storage;
    Storage.Name = C == Case::Virtual ? ".bss" : ".data";
    Storage.Type =
        C == Case::Virtual ? llvm::ELF::SHT_NOBITS : llvm::ELF::SHT_PROGBITS;
    Storage.VA = Base;
    Storage.Size = C == Case::OtherSection ? 4 : Data.Size;
    Storage.Flags = Data.Flags;
    Image.Sections.push_back(Storage);
    if (C == Case::OtherSection) {
      Storage.Name = ".data.next";
      Storage.VA = Array;
      Storage.Size = Data.Size - 4;
      Image.Sections.push_back(Storage);
    }
    Image.Symbols.push_back({"counter", Base, 4});
    Image.Symbols.push_back({"values", Array, C == Case::Straddle ? 15U : 16U});

    LowFunc Low;
    Low.Name = "indexed_update";
    Low.Entry = 0x401000;
    auto &Block = Low.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = Low.Entry;
    Block.EndAddr = Low.Entry + 0x30;
    auto Arg = NdVar::reg(x86reg::RDI, 8);
    auto Index = NdVar::tmp(0x100, 8), Bytes = NdVar::tmp(0x108, 8);
    auto Inner = NdVar::reg(x86reg::RDX, 8);
    auto Addr = NdVar::tmp(0x110, 8);
    auto Read = NdVar::reg(x86reg::RAX, 4);
    addAnchorOp(Block, NdOp::INT_AND, Index,
                {Arg, NdVar::scalar(C == Case::Outside ? 7 : 3, 8)});
    const auto Count = C == Case::Unbounded ? Arg : Index;
    if (C == Case::Shifted)
      addAnchorOp(Block, NdOp::INT_LEFT, Bytes, {Count, NdVar::scalar(2, 8)});
    else
      addAnchorOp(Block, NdOp::INT_MULT, Bytes, {Count, NdVar::scalar(4, 8)});
    const bool Scalar = C == Case::Scalar || C == Case::FixedScalar;
    auto Anchor = Scalar ? NdVar::scalar(Base, 8) : NdVar::address(Base, 8);
    if (C == Case::Object)
      Anchor = NdVar::dataAddress(Base, 8, Base);
    if (C == Case::WrongOwner)
      Anchor.AddressOwnerVA = Base + 24;
    auto Delta = C == Case::DisplacedAddress ? NdVar::address(4, 8)
                                             : NdVar::scalar(4, 8);
    if (C == Case::Swapped) {
      addAnchorOp(Block, NdOp::INT_ADD, Inner, {Bytes, Anchor});
      addAnchorOp(Block, NdOp::INT_ADD, Addr, {Delta, Inner});
    } else {
      addAnchorOp(Block, NdOp::INT_ADD, Inner, {Anchor, Bytes});
      addAnchorOp(Block, NdOp::INT_ADD, Addr, {Inner, Delta});
    }
    addAnchorOp(Block, NdOp::LOAD, Read, {Addr});
    addAnchorOp(Block, NdOp::STORE, {}, {Addr, Read});
    // The unadjusted sum can be observed independently.
    addAnchorOp(Block, NdOp::STORE, {}, {Inner, Read});
    addAnchorOp(Block, NdOp::RETURN, {}, {Read});
    if (C == Case::Dispatch || C == Case::LaterSlot) {
      JumpTable Table;
      Table.InsnAddr = Low.Entry;
      Table.AnalysisOnly = true;
      Table.HasBaseAddr = true;
      Table.BaseAddr = C == Case::LaterSlot ? Array + 8 : Array;
      Table.EntrySize = Table.EntryStride = 4;
      Table.StorageRanges.push_back({Table.BaseAddr, 4, 4, 1});
      Low.JumpTables.push_back(std::move(Table));
    }

    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    auto Med = Converter.convert(Low, Image.Arch, Image.Format);
    ASSERT_TRUE(verifyMedFunc(Med, "section-anchor"));
    const auto BasedAt = [&](const MedVar &Pointer, va_t Address) {
      const auto *Sum = sumOf(Med, Pointer);
      return Sum && Sum->Opcode == NdOp::INT_ADD &&
             llvm::any_of(llvm::ArrayRef(Sum->Inputs).take_front(2),
                          [&](const MedVar &V) {
                            return V.isConst() && V.ConstVal == Address &&
                                   isExactAddressProvenance(V.Provenance);
                          });
    };
    unsigned Checked = 0;
    for (const auto &B : Med.Blocks)
      for (const auto &Op : B.Ops) {
        if (Op.Opcode == NdOp::LOAD ||
            (Op.Opcode == NdOp::STORE && Checked == 1)) {
          EXPECT_EQ(BasedAt(Op.Inputs[0], Array),
                    C == Case::Plain || C == Case::Swapped ||
                        C == Case::Shifted || C == Case::Virtual ||
                        C == Case::Object || C == Case::FixedScalar);
          ++Checked;
        } else if (Op.Opcode == NdOp::STORE) {
          EXPECT_EQ(BasedAt(Op.Inputs[0], Base), !Scalar);
          ++Checked;
        }
      }
    EXPECT_EQ(Checked, 3U);
  }
}

TEST(MedConstantPropagation, AnArmPoolWordRebasesOnlyTheAddressItSupplies) {
  constexpr va_t Pool = 0x20100, Base = 0x30000;
  enum class Case { Fixed, Movable, Mutable, Code };
  for (Case C : {Case::Fixed, Case::Movable, Case::Mutable, Case::Code}) {
    SCOPED_TRACE(int(C));
    BinaryImage Image;
    Image.Arch = Arch::ARM;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::ELF;
    Image.LoadsAtLinkAddress = C != Case::Movable;
    auto &Text = Image.Segments.emplace_back();
    Text.VA = Pool;
    Text.Data = {0, 0, 3, 0};
    Text.Size = Text.FileSz = Text.Data.size();
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    if (C == Case::Mutable)
      Text.Flags = Text.Flags | SegmentFlags::Writable;
    Image.ARMCodeRegions.push_back(
        {Pool, Pool + 4,
         C == Case::Code ? ARMCodeRegionKind::ARM : ARMCodeRegionKind::Data});
    auto &Data = Image.Segments.emplace_back();
    Data.VA = Base;
    Data.Size = 24;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    auto &Storage = Image.Sections.emplace_back();
    Storage.Name = ".bss";
    Storage.Type = llvm::ELF::SHT_NOBITS;
    Storage.VA = Base;
    Storage.Size = Data.Size;
    Storage.Flags = Data.Flags;
    Image.Symbols.push_back({"counter", Base, 4});
    Image.Symbols.push_back({"values", Base + 4, 16});
    Image.Symbols.push_back({"bits", Base + 20, 4});

    LowFunc Low;
    Low.Name = "pool";
    Low.Entry = Pool - 0x40;
    auto &Block = Low.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = Low.Entry;
    Block.EndAddr = Pool;
    const auto Arg = NdVar::reg(armreg::R0, 4);
    const auto Anchor = NdVar::reg(armreg::R2, 4);
    addAnchorOp(Block, NdOp::LOAD, Anchor, {NdVar::address(Pool, 4)});
    addAnchorOp(Block, NdOp::INT_AND, NdVar::tmp(0, 4),
                {Arg, NdVar::scalar(3, 4)});
    addAnchorOp(Block, NdOp::INT_LEFT, NdVar::tmp(4, 4),
                {NdVar::tmp(0, 4), NdVar::scalar(2, 4)});
    addAnchorOp(Block, NdOp::INT_ADD, NdVar::tmp(8, 4),
                {Anchor, NdVar::tmp(4, 4)});
    addAnchorOp(Block, NdOp::INT_ADD, NdVar::tmp(12, 4),
                {NdVar::tmp(8, 4), NdVar::scalar(4, 4)});
    addAnchorOp(Block, NdOp::STORE, {}, {NdVar::tmp(12, 4), Arg});
    addAnchorOp(Block, NdOp::INT_ADD, NdVar::tmp(16, 4),
                {Anchor, NdVar::scalar(20, 4)});
    addAnchorOp(Block, NdOp::STORE, {}, {NdVar::tmp(16, 4), Anchor});
    addAnchorOp(Block, NdOp::LOAD, Arg, {Anchor});
    addAnchorOp(Block, NdOp::RETURN, {}, {NdVar::reg(armreg::LR, 4)});

    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto Med = Converter.convert(Low, Image.Arch, Image.Format);
    ASSERT_TRUE(verifyMedFunc(Med, "literal-anchor"));
    unsigned Checked = 0;
    for (const auto &Block : Med.Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.Opcode == NdOp::STORE && !Checked) {
          const auto *Sum = sumOf(Med, Op.Inputs[0]);
          ASSERT_TRUE(Sum);
          EXPECT_EQ(Sum->Inputs[0] ==
                        MedVar::makeConst(
                            Base + 4, 4, ConstantAddressProvenance::DataAddress,
                            Base),
                    C == Case::Fixed);
          ++Checked;
        } else if (Op.Opcode == NdOp::STORE) {
          EXPECT_EQ(Op.Inputs[0] == MedVar::makeConst(
                                        Base + 20, 4,
                                        ConstantAddressProvenance::DataAddress,
                                        Base),
                    C == Case::Fixed);
          // The stored word retains the original bits. In a movable
          // image the unrelocated pool word is already a known scalar.
          if (C == Case::Movable) {
            EXPECT_EQ(
                Op.Inputs[1],
                MedVar::makeConst(Base, 4, ConstantAddressProvenance::Scalar));
          } else {
            const auto *Source = sumOf(Med, Op.Inputs[1]);
            ASSERT_TRUE(Source);
            EXPECT_EQ(Source->Opcode, NdOp::LOAD);
          }
          ++Checked;
        } else if (Op.Opcode == NdOp::LOAD && Checked == 2) {
          EXPECT_EQ(Op.Inputs[0] == MedVar::makeConst(
                                        Base, 4,
                                        ConstantAddressProvenance::DataAddress,
                                        Base),
                    C == Case::Fixed);
          ++Checked;
        }
      }
    EXPECT_EQ(Checked, 3U);
  }
}

TEST(MedConstantPropagation, RelativeLookupNeedsEveryReachableRow) {
  enum class Case {
    Fallthrough,
    Taken,
    Swapped,
    Before,
    Stripped,
    Mask,
    OtherEdge,
    OtherIndex,
    InteriorRoot,
    ReferencedCode,
    OtherPath,
    WrongOwner,
    HighBits,
    WrongBase,
    Code,
    Mutable,
    Relocated,
    NonAffine,
    ShortObject,
    Dispatch,
    OutOfBounds,
    Native,
    NativeBefore,
    NativeWide,
    NativeUnscaled,
    NativeHighBits
  };
  for (Case C : {Case::Fallthrough,    Case::Taken,         Case::Swapped,
                 Case::Before,         Case::Stripped,      Case::Mask,
                 Case::OtherEdge,      Case::OtherIndex,    Case::InteriorRoot,
                 Case::ReferencedCode, Case::OtherPath,     Case::WrongOwner,
                 Case::HighBits,       Case::WrongBase,     Case::Code,
                 Case::Mutable,        Case::Relocated,     Case::NonAffine,
                 Case::ShortObject,    Case::Dispatch,      Case::OutOfBounds,
                 Case::Native,         Case::NativeBefore,  Case::NativeWide,
                 Case::NativeUnscaled, Case::NativeHighBits}) {
    SCOPED_TRACE(int(C));
    constexpr va_t Table = 0x402004;
    const bool Native = C == Case::Native || C == Case::NativeBefore ||
                        C == Case::NativeWide || C == Case::NativeUnscaled ||
                        C == Case::NativeHighBits;
    const va_t Rows =
        C == Case::Before || C == Case::NativeBefore ? 0x401000 : 0x404000;
    const unsigned Count = C == Case::Mask ? 2 : 3;
    BinaryImage Image;
    Image.Arch = Native ? Arch::AArch64 : Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    Image.Base = 0x400000;
    const auto Map = [&](const char *Name, va_t Base, unsigned Size,
                         SegmentFlags Flags) {
      auto &Seg = Image.Segments.emplace_back();
      auto &Sec = Image.Sections.emplace_back();
      Sec.Name = Name;
      Sec.Type = llvm::ELF::SHT_PROGBITS;
      Sec.VA = Seg.VA = Base;
      Sec.Size = Sec.FileSz = Seg.Size = Seg.FileSz = Size;
      Sec.FileOff = Seg.FileOff = Base - Image.Base;
      Sec.Flags = Seg.Flags = Flags | SegmentFlags::Readable;
      Seg.Data.resize(Size);
    };
    Map(".rodata", Table, 20,
        C == Case::Mutable ? SegmentFlags::Writable : SegmentFlags::None);
    // The table has no size symbol. There are eight padding bytes before
    // the next object, and no guarantee they describe a fourth row.
    for (unsigned I = 0; I != Count; ++I)
      writeLE<uint32_t>(&Image.Segments[0].Data[4 * I],
                        Rows - Table + I * 24 +
                            (C == Case::NonAffine && I == 2 ? 1 : 0));
    if (C == Case::Relocated)
      Image.DataPtrRelocSlots.insert(Table + 4);
    Map(".data", Rows, Count * 24,
        C == Case::Code ? SegmentFlags::Executable : SegmentFlags::Writable);
    if (C != Case::Stripped)
      Image.Symbols.push_back(
          {"rows", Rows, Count * 24 - unsigned(C == Case::ShortObject)});

    LowFunc Low;
    Low.Name = "find";
    Low.Entry = 0x400100;
    Low.Blocks.resize(3);
    for (unsigned I = 0; I != Low.Blocks.size(); ++I) {
      auto &Block = Low.Blocks[I];
      Block.Id = I;
      Block.StartAddr = Low.Entry + I * 0x40;
      Block.EndAddr = Block.StartAddr + 0x40;
    }
    auto &Guard = Low.Blocks[0];
    auto &Use = Low.Blocks[1];
    auto &Miss = Low.Blocks[2];
    Guard.Succs = {1, 2};
    Use.Preds = Miss.Preds = {0};
    const auto &TRI = getTargetRegInfo(Image.Arch);
    const auto Arg = NdVar::reg(TRI.IntParamRegs.front(), 8);
    const auto Key = NdVar::tmp(0x100, 4);
    const auto Skip = NdVar::tmp(0x108, 1);
    const auto Index = NdVar::tmp(0x110, 8);
    const auto Bytes = NdVar::tmp(0x118, 8);
    const auto Slot = NdVar::tmp(0x120, 8);
    const auto Entry = NdVar::tmp(0x128, 4);
    const auto Distance = NdVar::tmp(0x130, 8);
    const auto Result = NdVar::reg(TRI.IntReturnReg, 8);
    auto Base = NdVar::address(Table, 8);
    if (C == Case::WrongOwner)
      Base.AddressOwnerVA = Rows;
    if (C == Case::InteriorRoot)
      Low.ModuleAnalysisRoots.insert(Use.StartAddr + 4);
    if (C == Case::ReferencedCode)
      Image.CodeRefTargets.insert(Use.StartAddr);
    const auto Limit = NdVar::scalar(C == Case::OutOfBounds ? 3 : 2, 4);
    addAnchorOp(Guard, NdOp::SUBBYTES, Key, {Arg, NdVar::scalar(0, 4)});
    if (C == Case::Taken)
      addAnchorOp(Guard, NdOp::INT_LESSEQUAL, Skip, {Key, Limit});
    else
      addAnchorOp(Guard, NdOp::INT_LESS, Skip, {Limit, Key});
    const auto &Target = C == Case::Taken || C == Case::OtherEdge ? Use : Miss;
    addAnchorOp(Guard, NdOp::COND_BR, {},
                {NdVar::cst(Target.StartAddr, 8), Skip});
    if (C == Case::Mask)
      addAnchorOp(Use, NdOp::INT_AND, Index, {Arg, NdVar::scalar(1, 8)});
    else
      addAnchorOp(Use, NdOp::INT_ZEXT, Index,
                  {C == Case::OtherIndex ? NdVar::reg(x86reg::RSI, 4) : Key});
    if (Native) {
      // LDRSW with a W register scaled by four, an X register, or no scale.
      const bool Wide = C == Case::NativeWide || C == Case::NativeHighBits;
      const uint32_t Word = Wide                        ? 0xb8a87928
                            : C == Case::NativeUnscaled ? 0xb8a84928
                                                        : 0xb8a85928;
      const auto Input = C == Case::NativeHighBits ? Arg : (Wide ? Index : Key);
      addAnchorOp(Use, NdOp::INTRINSIC, Entry,
                  {NdVar::cst(uint64_t(Intrinsic::A64_LoadRegisterOffset),
                              sizeof(Intrinsic)),
                   Base, Input, NdVar::cst(Word, 4)});
    } else {
      const auto Offset = C == Case::HighBits ? Arg : Index;
      if (C == Case::Swapped) {
        addAnchorOp(Use, NdOp::INT_LEFT, Bytes, {Offset, NdVar::scalar(2, 8)});
        addAnchorOp(Use, NdOp::INT_ADD, Slot, {Bytes, Base});
      } else {
        addAnchorOp(Use, NdOp::INT_MULT, Bytes, {Offset, NdVar::scalar(4, 8)});
        addAnchorOp(Use, NdOp::INT_ADD, Slot, {Base, Bytes});
      }
      addAnchorOp(Use, NdOp::LOAD, Entry, {Slot});
    }
    addAnchorOp(Use, NdOp::INT_SEXT, Distance, {Entry});
    if (C == Case::Swapped)
      addAnchorOp(Use, NdOp::INT_ADD, Result, {Base, Distance});
    else
      addAnchorOp(Use, NdOp::INT_ADD, Result,
                  {Distance,
                   C == Case::WrongBase ? NdVar::address(Table + 4, 8) : Base});
    addAnchorOp(Use, NdOp::RETURN, {}, {Result});
    if (C == Case::OtherPath) {
      Miss.Succs = {1};
      Use.Preds.push_back(2);
      addAnchorOp(Miss, NdOp::BRANCH, {}, {NdVar::cst(Use.StartAddr, 8)});
    } else
      addAnchorOp(Miss, NdOp::RETURN, {}, {NdVar::scalar(0, 8)});
    if (C == Case::Dispatch) {
      auto &Jump = Low.JumpTables.emplace_back();
      Jump.InsnAddr = Low.Entry;
      Jump.AnalysisOnly = true;
      Jump.HasBaseAddr = true;
      Jump.BaseAddr = Table + 4;
      Jump.EntrySize = Jump.EntryStride = 4;
      Jump.StorageRanges.push_back({Jump.BaseAddr, 4, 4, 1});
    }

    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto Med = Converter.convert(Low, Image.Arch, Image.Format);
    ASSERT_TRUE(verifyMedFunc(Med, "relative-lookup"));
    bool Found = false;
    for (const auto &Block : Med.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::RETURN && Op.NumInputs &&
            !Op.Inputs[0].isConst()) {
          Found = true;
          const auto *Sum = sumOf(Med, Op.Inputs[0]);
          ASSERT_NE(Sum, nullptr);
          ASSERT_EQ(Sum->Opcode, NdOp::INT_ADD);
          const auto Side = Sum->Inputs[0].isConst() ? 0 : 1;
          const auto &Object = Sum->Inputs[Side];
          ASSERT_TRUE(Object.isConst());
          const bool Expected = C == Case::Fallthrough || C == Case::Taken ||
                                C == Case::Swapped || C == Case::Before ||
                                C == Case::Stripped || C == Case::Mask ||
                                C == Case::Native || C == Case::NativeBefore ||
                                C == Case::NativeWide;
          EXPECT_EQ(Object.ConstVal,
                    Expected ? Rows : Table + (C == Case::WrongBase ? 4 : 0));
          if (Object.ConstVal != Rows)
            continue;
          EXPECT_TRUE(isDataAddressProvenance(Object.Provenance));
          EXPECT_EQ(Object.AddressOwnerVA, Rows);
          const auto *Product = sumOf(Med, Sum->Inputs[1 - Side]);
          ASSERT_NE(Product, nullptr);
          ASSERT_TRUE(Product->Inputs[1].isConst());
          if (!Native) {
            EXPECT_EQ(Product->Opcode, NdOp::INT_MULT);
            EXPECT_EQ(Product->Inputs[1].ConstVal, 24U);
            continue;
          }
          EXPECT_EQ(Product->Opcode, NdOp::INT_SUB);
          EXPECT_EQ(Product->Inputs[1].ConstVal, Rows - Table);
          const auto *Extend = sumOf(Med, Product->Inputs[0]);
          ASSERT_NE(Extend, nullptr);
          ASSERT_EQ(Extend->Opcode, NdOp::INT_SEXT);
          const auto *Original = sumOf(Med, Extend->Inputs[0]);
          ASSERT_NE(Original, nullptr);
          EXPECT_EQ(Original->Opcode, NdOp::INTRINSIC);
          EXPECT_EQ(Original->Inputs[1].ConstVal, Table);
        }
    EXPECT_TRUE(Found);
  }
}

TEST(MedConstantPropagation, ATableAtADistanceFromTheImageBaseIsItsAddress) {
  // MSVC keeps the image's base in a register and reads a table as
  // `[base + index * 4 + distance]`, or forms `index * 4 + distance` first.
  // The base and the distance are the table's address, which a rebuilt image
  // places anew, wherever the index is added.
  constexpr va_t Base = 0x140000000, Table = Base + 0x3000;
  enum class Index {
    Product,
    Shift,
    Masked,
    Byte,
    Plain,
    SignedByte,
    TimesOne,
    ShiftedByNone,
    WideMask
  };
  struct Case {
    const char *Name;
    Index Kind = Index::Product;
    uint64_t Distance = 0x3000;
    /// The constant the register holds.
    NdVar Held = NdVar::address(Base, 8);
    bool DistanceFirst = false;
    uint32_t HeaderBytes = 0x1000;
    bool Formed = true;
    /// One instruction adds the last two terms, as an operand's base and
    /// displacement are added.
    bool OneOperand = false;
    /// The distance is a constant the loader relocates.
    bool RelocatedDistance = false;
    /// The sum of two terms is the second operand of the last addition.
    bool SumSecond = false;
    /// The loader maps the headers, as it does for most images.
    bool HeadersMapped = false;
    /// A second instruction reads the sum of two terms, at a distance of
    /// its own.
    bool SumReadTwice = false;
    /// A temporary nothing reads copies the sum of two terms, as one whose
    /// readers took the sum itself does.
    bool SumCopied = false;
    /// The table is one a dispatch of the function reads.
    bool DispatchTable = false;
    /// A register holds the sum of two terms, and a call follows that may
    /// take it for an argument.
    bool SumInRegister = false;
    /// A register copies that sum for the call instead.
    bool SumCopiedForCall = false;
    /// The section at the distance holds code.
    bool InCode = false;
  };
  const Case Cases[] = {
      {"an index times its element size"},
      {"the distance added to the index first", Index::Product, 0x3000,
       NdVar::address(Base, 8), true},
      {"the sum of two terms added second", Index::Product, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, true, false, false, true},
      {"the base added to the other two first", Index::Product, 0x3000,
       NdVar::address(Base, 8), true, 0x1000, true, false, false, true},
      {"a sum two instructions read", Index::Product, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, true, false, false, false, false,
       true},
      {"a sum a register holds for a call", Index::Product, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, true, false, false, false, false,
       false, false, false, true},
      {"a sum a register copies for a call", Index::Product, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, true, false, false, false, false,
       false, false, false, false, true},
      {"a sum a temporary nothing reads copies", Index::Product, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, true, false, false, false, false,
       false, true},
      // The place may be code there, or a table no object names.
      {"a distance into a section of code", Index::Product, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, false, true, false, false, false,
       false, false, false, false, false, true},
      // A switch stands for the reads of its tables, and names them.
      {"a table of the function's own dispatch", Index::Product, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, false, true, false, false, false,
       false, false, true},
      {"an index shifted", Index::Shift},
      {"an index under a mask", Index::Masked},
      {"an index widened from a byte", Index::Byte},
      // Either term may be the distance then, unless the instruction says
      // which: the base register of an operand and its displacement.
      {"a term of any size", Index::Plain, 0x3000, NdVar::address(Base, 8),
       false, 0x1000, false},
      {"the index of an operand on the base", Index::Plain, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, true, true},
      {"an operand that has the base for its index", Index::Plain, 0x3000,
       NdVar::address(Base, 8), true, 0x1000, false, true},
      {"a product with one", Index::TimesOne, 0x3000, NdVar::address(Base, 8),
       false, 0x1000, false},
      {"a shift by nothing", Index::ShiftedByNone, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, false},
      {"a mask as wide as a distance", Index::WideMask, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, false},
      {"a byte that may be negative", Index::SignedByte, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, false},
      // The headers are the object the base names.
      {"a distance inside the headers", Index::Product, 0x200,
       NdVar::address(Base, 8), false, 0x1000, false},
      {"a distance past the image", Index::Product, 0x900000,
       NdVar::address(Base, 8), false, 0x1000, false},
      {"a distance inside headers the loader maps", Index::Product, 0x200,
       NdVar::address(Base, 8), false, 0x1000, false, false, false, false,
       true},
      {"another address", Index::Product, 0x2000,
       NdVar::address(Base + 0x1000, 8), false, 0x1000, false},
      {"a distance the loader moves itself", Index::Product, 0x3000,
       NdVar::address(Base, 8), false, 0x1000, false, false, true},
      {"a number that equals the base", Index::Product, 0x3000,
       NdVar::scalar(Base, 8), false, 0x1000, false},
      {"an image without headers of its own", Index::Product, 0x3000,
       NdVar::address(Base, 8), false, 0, false},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(C.Name);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    Image.Base = Base;
    Image.PEHeaderBytes = C.HeaderBytes;
    Segment Data;
    Data.Name = ".data";
    Data.VA = Base + 0x2000;
    Data.Size = 0x2000;
    Data.Flags = C.InCode ? SegmentFlags::Readable | SegmentFlags::Executable
                          : SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.assign(Data.Size, 0);
    Image.Segments.push_back(std::move(Data));
    if (C.HeadersMapped) {
      Segment Headers;
      Headers.Name = "<PE headers>";
      Headers.VA = Base;
      Headers.Size = C.HeaderBytes;
      Headers.Flags = SegmentFlags::Readable;
      Headers.Data.assign(Headers.Size, 0);
      Image.Segments.push_back(std::move(Headers));
    }
    const auto &TRI = getTargetRegInfo(Arch::X64);
    const NdVar Register = NdVar::reg(x86reg::R14, 8);
    const NdVar Count = NdVar::reg(x86reg::RCX, 8);
    const NdVar Result = NdVar::reg(TRI.IntReturnReg, 4);
    LowFunc Low;
    Low.Entry = 0x140001000;
    Low.Name = "reads_a_table";
    Low.Blocks.resize(1);
    Low.Blocks[0].Id = 0;
    Low.Blocks[0].StartAddr = Low.Entry;
    Low.Blocks[0].EndAddr = Low.Entry + 0x20;
    // Each operation is an instruction of its own, but for the two an
    // operand adds.
    va_t At = Low.Entry;
    const auto Add = [&](NdOp Opcode, NdVar Output,
                         std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Output = Output;
      Op.Addr = At;
      Op.Seq = static_cast<int>(Low.Blocks[0].Ops.size());
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Low.Blocks[0].Ops.push_back(Op);
    };
    Add(NdOp::COPY, Register, {C.Held});
    At += 4;
    const NdVar Term = NdVar::tmp(0x100, 8);
    switch (C.Kind) {
    case Index::Product:
      Add(NdOp::INT_MULT, Term, {Count, NdVar::scalar(4, 8)});
      break;
    case Index::Shift:
      Add(NdOp::INT_LEFT, Term, {Count, NdVar::scalar(2, 8)});
      break;
    case Index::Masked:
      Add(NdOp::INT_AND, Term, {Count, NdVar::scalar(0x3F, 8)});
      break;
    case Index::Byte:
      Add(NdOp::INT_ZEXT, Term, {NdVar::reg(x86reg::RCX, 1)});
      break;
    case Index::SignedByte:
      Add(NdOp::INT_SEXT, Term, {NdVar::reg(x86reg::RCX, 1)});
      break;
    case Index::Plain:
      Add(NdOp::COPY, Term, {Count});
      break;
    case Index::TimesOne:
      Add(NdOp::INT_MULT, Term, {Count, NdVar::scalar(1, 8)});
      break;
    case Index::ShiftedByNone:
      Add(NdOp::INT_LEFT, Term, {Count, NdVar::scalar(0, 8)});
      break;
    case Index::WideMask:
      Add(NdOp::INT_AND, Term, {Count, NdVar::scalar(0xFFFFF, 8)});
      break;
    }
    const NdVar Inner = C.SumInRegister ? NdVar::reg(x86reg::R8, 8)
                                        : NdVar::tmp(0x108, 8),
                Address = NdVar::tmp(0x110, 8);
    const NdVar Distance = C.RelocatedDistance ? NdVar::address(C.Distance, 8)
                                               : NdVar::scalar(C.Distance, 8);
    At += 4;
    // The operation that adds the index, and as which operand.
    const int IndexSeq = static_cast<int>(Low.Blocks[0].Ops.size());
    const va_t IndexAt = At;
    const unsigned IndexInput = C.DistanceFirst ? 0 : 1;
    Add(NdOp::INT_ADD, Inner,
        {C.DistanceFirst ? Term : Register, C.DistanceFirst ? Distance : Term});
    if (C.SumCopied)
      Add(NdOp::COPY, NdVar::tmp(0x128, 8), {Inner});
    if (!C.OneOperand)
      At += 4;
    const NdVar Outer = C.DistanceFirst ? Register : Distance;
    Add(NdOp::INT_ADD, Address,
        {C.SumSecond ? Outer : Inner, C.SumSecond ? Inner : Outer});
    Add(NdOp::LOAD, Result, {Address});
    if (C.SumCopiedForCall) {
      At += 4;
      Add(NdOp::COPY, NdVar::reg(x86reg::R8, 8), {Inner});
    }
    if (C.SumInRegister || C.SumCopiedForCall) {
      At += 4;
      Add(NdOp::CALL, {}, {NdVar::cst(Low.Entry + 0x800, 8)});
    }
    constexpr uint64_t Further = 0x400;
    if (C.SumReadTwice) {
      const NdVar Second = NdVar::tmp(0x118, 8), Read = NdVar::tmp(0x120, 4);
      At += 4;
      Add(NdOp::INT_ADD, Second,
          {Inner, NdVar::scalar(C.Distance + Further, 8)});
      Add(NdOp::LOAD, Read, {Second});
      Add(NdOp::INT_ADD, Result, {Result, Read});
    }
    Add(NdOp::RETURN, {}, {Result});
    if (C.DispatchTable) {
      JumpTable Dispatch;
      Dispatch.AnalysisOnly = true;
      Dispatch.InsnAddr = At;
      Dispatch.BaseAddr = Base + C.Distance;
      Dispatch.HasBaseAddr = true;
      Dispatch.EntrySize = Dispatch.EntryStride = 4;
      Dispatch.StorageRanges.push_back({Base + C.Distance, 4, 4, 16});
      Low.JumpTables.push_back(std::move(Dispatch));
    }
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto Med = Converter.convert(Low, Arch::X64, BinaryFormat::COFF);
    ASSERT_TRUE(verifyMedFunc(Med, "image-relative-table"));
    // The address each load reads through, and the constants added into it.
    std::vector<const MedOp *> Loads;
    for (const auto &Block : Med.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::LOAD)
          Loads.push_back(&Op);
    ASSERT_EQ(Loads.size(), C.SumReadTwice ? 2U : 1U);
    const auto FormedAt = [&](const MedOp &Load, uint64_t Distance) {
      const MedOp *Sum = sumOf(Med, Load.Inputs[0]);
      return Sum && Sum->Opcode == NdOp::INT_ADD && Sum->NumInputs == 2 &&
             llvm::any_of(llvm::ArrayRef(Sum->Inputs).take_front(2),
                          [&](const MedVar &Input) {
                            return Input.isConst() &&
                                   Input.ConstVal == Base + Distance &&
                                   Input.Provenance ==
                                       ConstantAddressProvenance::DataAddress;
                          });
    };
    const bool Formed = FormedAt(*Loads.front(), C.Distance);
    EXPECT_EQ(Formed, C.Formed);
    if (C.SumReadTwice)
      EXPECT_TRUE(FormedAt(*Loads.back(), C.Distance + Further));
    if (C.Formed) {
      // A switch names its selector as an operand of the addition that
      // holds it: that operation stays, with the index where it was.
      const MedOp *Holder = nullptr;
      for (const auto &Block : Med.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Addr == IndexAt && Op.OriginSeq == IndexSeq)
            Holder = &Op;
      ASSERT_NE(Holder, nullptr);
      EXPECT_EQ(Holder->Opcode, NdOp::INT_ADD);
      ASSERT_EQ(Holder->NumInputs, 2U);
      EXPECT_FALSE(Holder->Inputs[IndexInput].isConst());
      // Its other term is the address, of the last instruction to read it.
      // A register keeps the sum it was given.
      EXPECT_EQ(Holder->Inputs[1 - IndexInput].ConstVal,
                C.SumInRegister || C.SumCopiedForCall
                    ? Base
                    : Base + C.Distance + (C.SumReadTwice ? Further : 0));
    }
    if (C.Formed)
      EXPECT_EQ(Base + C.Distance, Table);
    else
      // The distance stays the number the code holds.
      EXPECT_TRUE(llvm::none_of(Med.Blocks, [&](const MedBlock &Block) {
        return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
          return llvm::any_of(
              llvm::ArrayRef(Op.Inputs).take_front(Op.NumInputs),
              [&](const MedVar &Input) {
                return Input.isConst() && Input.ConstVal == Base + C.Distance &&
                       C.Distance && isAddressProvenance(Input.Provenance) &&
                       Base + C.Distance != C.Held.Offset;
              });
        });
      }));
  }
}

TEST(MedConstantPropagation, ASumAJoinCarriesKeepsItsTerms) {
  // The sum of the base and the index is also a value of its own, which one
  // path carries to a join. The table read forms its address beside it.
  constexpr va_t Base = 0x140000000, Distance = 0x3000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.PEHeaderBytes = 0x1000;
  Segment Data;
  Data.Name = ".data";
  Data.VA = Base + 0x2000;
  Data.Size = 0x4000;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.assign(Data.Size, 0);
  Image.Segments.push_back(std::move(Data));
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const NdVar Register = NdVar::reg(x86reg::R14, 8);
  const NdVar Count = NdVar::reg(x86reg::RCX, 8);
  const NdVar Other = NdVar::reg(x86reg::RDX, 8);
  const NdVar Carried = NdVar::reg(x86reg::RSI, 8);
  const NdVar Result = NdVar::reg(TRI.IntReturnReg, 4);
  LowFunc Low;
  Low.Entry = 0x140001000;
  Low.Name = "reads_a_table_and_keeps_the_sum";
  Low.Blocks.resize(3);
  for (int I = 0; I < 3; ++I) {
    Low.Blocks[I].Id = I;
    Low.Blocks[I].StartAddr = Low.Entry + 0x40 * I;
    Low.Blocks[I].EndAddr = Low.Blocks[I].StartAddr + 0x40;
  }
  Low.Blocks[0].Succs = {2, 1};
  Low.Blocks[1].Preds = {0};
  Low.Blocks[1].Succs = {2};
  Low.Blocks[2].Preds = {0, 1};
  const auto Add = [&](int Block, NdOp Opcode, NdVar Output,
                       std::initializer_list<NdVar> Inputs) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    Op.Addr = Low.Blocks[Block].StartAddr + 4 * Low.Blocks[Block].Ops.size();
    Op.Seq = static_cast<int>(Low.Blocks[Block].Ops.size());
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    Low.Blocks[Block].Ops.push_back(Op);
  };
  const NdVar Term = NdVar::tmp(0x100, 8), Inner = NdVar::tmp(0x108, 8),
              Address = NdVar::tmp(0x110, 8), Skip = NdVar::tmp(0x118, 1);
  Add(0, NdOp::COPY, Register, {NdVar::address(Base, 8)});
  Add(0, NdOp::INT_MULT, Term, {Count, NdVar::scalar(4, 8)});
  Add(0, NdOp::INT_ADD, Inner, {Register, Term});
  Add(0, NdOp::INT_ADD, Address, {Inner, NdVar::scalar(Distance, 8)});
  Add(0, NdOp::LOAD, Result, {Address});
  Add(0, NdOp::COPY, Carried, {Inner});
  Add(0, NdOp::INT_EQUAL, Skip, {Other, NdVar::scalar(0, 8)});
  Add(0, NdOp::COND_BR, {}, {NdVar::cst(Low.Blocks[2].StartAddr, 8), Skip});
  Add(1, NdOp::COPY, Carried, {Other});
  Add(2, NdOp::STORE, {}, {NdVar::address(Base + 0x5000, 8), Carried});
  Add(2, NdOp::RETURN, {}, {Result});
  LowToMedConverter Converter;
  Converter.setBinaryImage(&Image);
  const auto Med = Converter.convert(Low, Arch::X64, BinaryFormat::COFF);
  ASSERT_TRUE(verifyMedFunc(Med, "image-relative-table-and-its-sum"));
  const MedOp *Load = nullptr, *Store = nullptr;
  const PhiNode *Join = nullptr;
  for (const auto &Block : Med.Blocks) {
    for (const auto &Phi : Block.Phis)
      Join = &Phi;
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode == NdOp::LOAD)
        Load = &Op;
      if (Op.Opcode == NdOp::STORE)
        Store = &Op;
    }
  }
  ASSERT_NE(Load, nullptr);
  ASSERT_NE(Store, nullptr);
  ASSERT_NE(Join, nullptr);
  const auto HasAddress = [&](const MedOp *Sum) {
    return Sum &&
           llvm::any_of(llvm::ArrayRef(Sum->Inputs).take_front(Sum->NumInputs),
                        [&](const MedVar &Input) {
                          return Input.isConst() &&
                                 Input.ConstVal == Base + Distance;
                        });
  };
  EXPECT_TRUE(HasAddress(sumOf(Med, Load->Inputs[0])));
  // What the join takes from the first path is still the base and the index.
  bool Carries = false;
  for (const auto &[Block, Value] : Join->Args)
    if (const MedOp *Sum = sumOf(Med, Value);
        Sum && Sum->Opcode == NdOp::INT_ADD) {
      Carries = true;
      EXPECT_FALSE(HasAddress(Sum));
      EXPECT_TRUE(
          llvm::any_of(llvm::ArrayRef(Sum->Inputs).take_front(Sum->NumInputs),
                       [&](const MedVar &Input) {
                         return Input.isConst() && Input.ConstVal == Base;
                       }));
    }
  EXPECT_TRUE(Carries);
}

TEST(MedConstantPropagation, ADistanceAddedToTheBaseFirstKeepsTheIndex) {
  // The base and the distance are added in a block that lies behind the one
  // that adds the index, so the fold meets the index first. That sum is an
  // address by itself, which the index is then added to.
  constexpr va_t Base = 0x140000000, Distance = 0x3000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.PEHeaderBytes = 0x1000;
  Segment Data;
  Data.Name = ".data";
  Data.VA = Base + 0x2000;
  Data.Size = 0x4000;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.assign(Data.Size, 0);
  Image.Segments.push_back(std::move(Data));
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const NdVar Register = NdVar::reg(x86reg::R14, 8);
  const NdVar Count = NdVar::reg(x86reg::RCX, 8);
  const NdVar Result = NdVar::reg(TRI.IntReturnReg, 4);
  // The entry, the reader, and the block the entry jumps to first.
  enum { Entry, Reader, Former, Blocks };
  LowFunc Low;
  Low.Entry = 0x140001000;
  Low.Name = "adds_the_index_last";
  Low.Blocks.resize(Blocks);
  for (int I = 0; I < Blocks; ++I) {
    Low.Blocks[I].Id = I;
    Low.Blocks[I].StartAddr = Low.Entry + 0x40 * I;
    Low.Blocks[I].EndAddr = Low.Blocks[I].StartAddr + 0x40;
  }
  Low.Blocks[Entry].Succs = {Former};
  Low.Blocks[Former].Preds = {Entry};
  Low.Blocks[Former].Succs = {Reader};
  Low.Blocks[Reader].Preds = {Former};
  const auto Add = [&](int Block, NdOp Opcode, NdVar Output,
                       std::initializer_list<NdVar> Inputs) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    Op.Addr = Low.Blocks[Block].StartAddr + 4 * Low.Blocks[Block].Ops.size();
    Op.Seq = static_cast<int>(Low.Blocks[Block].Ops.size());
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    Low.Blocks[Block].Ops.push_back(Op);
  };
  const NdVar Term = NdVar::tmp(0x100, 8), Formed = NdVar::tmp(0x108, 8),
              Address = NdVar::tmp(0x110, 8);
  Add(Entry, NdOp::COPY, Register, {NdVar::address(Base, 8)});
  Add(Entry, NdOp::BRANCH, {}, {NdVar::cst(Low.Blocks[Former].StartAddr, 8)});
  Add(Reader, NdOp::INT_MULT, Term, {Count, NdVar::scalar(4, 8)});
  Add(Reader, NdOp::INT_ADD, Address, {Formed, Term});
  Add(Reader, NdOp::LOAD, Result, {Address});
  Add(Reader, NdOp::RETURN, {}, {Result});
  Add(Former, NdOp::INT_ADD, Formed, {Register, NdVar::scalar(Distance, 8)});
  Add(Former, NdOp::BRANCH, {}, {NdVar::cst(Low.Blocks[Reader].StartAddr, 8)});
  LowToMedConverter Converter;
  Converter.setBinaryImage(&Image);
  const auto Med = Converter.convert(Low, Arch::X64, BinaryFormat::COFF);
  ASSERT_TRUE(verifyMedFunc(Med, "image-relative-table-index-last"));
  const MedOp *Load = nullptr;
  for (const auto &Block : Med.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::LOAD)
        Load = &Op;
  ASSERT_NE(Load, nullptr);
  const MedOp *Sum = sumOf(Med, Load->Inputs[0]);
  ASSERT_NE(Sum, nullptr);
  ASSERT_EQ(Sum->Opcode, NdOp::INT_ADD);
  ASSERT_EQ(Sum->NumInputs, 2U);
  // The address, written out or in the register that formed it, and the
  // index.
  unsigned Addresses = 0, Indexes = 0;
  for (const MedVar &Input : llvm::ArrayRef(Sum->Inputs).take_front(2)) {
    MedVar Value = Input;
    for (const auto &Block : Med.Blocks)
      for (const auto &Op : Block.Ops)
        if (!Input.isConst() && Op.Output == Input && Op.Opcode == NdOp::COPY &&
            Op.Inputs[0].isConst())
          Value = Op.Inputs[0];
    if (Value.isConst() && Value.ConstVal == Base + Distance &&
        isAddressProvenance(Value.Provenance))
      ++Addresses;
    else if (!Value.isConst())
      ++Indexes;
  }
  EXPECT_EQ(Addresses, 1U);
  EXPECT_EQ(Indexes, 1U);
}

TEST(MedConstantPropagation, ABaseHeldThroughJoinsAddressesItsTable) {
  // A function sets the register again where a call ends its value, and a
  // loop joins the two settings twice: each join carries the other. An
  // instruction forms the base only as propagation folds it, after the
  // solver has replaced what it could, and the second lies behind the reader.
  constexpr va_t Base = 0x140000000;
  struct Case {
    const char *Name;
    NdVar First = NdVar::address(Base, 8);
    NdVar Second = NdVar::address(Base, 8);
    uint64_t Distance = 0x3000;
    bool Formed = true;
    /// The register and the distance alone, with no index.
    bool TwoTerms = false;
    /// Another register holds the base, which the function stores.
    bool BaseBeside = false;
    /// The distance leads into a table a dispatch of the function reads.
    bool DispatchTable = false;
  };
  const Case Cases[] = {
      {"the base on both paths"},
      {"the base and a distance alone", NdVar::address(Base, 8),
       NdVar::address(Base, 8), 0x3000, true, true},
      {"a distance into a table of the function's own dispatch",
       NdVar::address(Base, 8), NdVar::address(Base, 8), 0x3000, false, true,
       false, true},
      {"another address on one path", NdVar::address(Base, 8),
       NdVar::address(Base + 0x2000, 8), 0x3000, false},
      {"a number that equals the base on one path", NdVar::address(Base, 8),
       NdVar::scalar(Base, 8), 0x3000, false},
      {"another address on both paths", NdVar::address(Base + 0x2000, 8),
       NdVar::address(Base + 0x2000, 8), 0x2000, false},
      {"another address on both paths of a function that has the base",
       NdVar::address(Base + 0x2000, 8), NdVar::address(Base + 0x2000, 8),
       0x2000, false, false, true},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(C.Name);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    Image.Base = Base;
    Image.PEHeaderBytes = 0x1000;
    Segment Data;
    Data.Name = ".data";
    Data.VA = Base + 0x2000;
    Data.Size = 0x4000;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.assign(Data.Size, 0);
    Image.Segments.push_back(std::move(Data));
    const auto &TRI = getTargetRegInfo(Arch::X64);
    const NdVar Register = NdVar::reg(x86reg::R14, 8);
    const NdVar Count = NdVar::reg(x86reg::RCX, 8);
    const NdVar Left = NdVar::reg(x86reg::RDX, 8);
    const NdVar Result = NdVar::reg(TRI.IntReturnReg, 4);
    // The entry, the head of the loop, the reader, the exit, and the block
    // that sets the register again on the way to the reader.
    enum { Entry, Head, Reader, Exit, Again, Blocks };
    LowFunc Low;
    Low.Entry = 0x140001000;
    Low.Name = "reads_a_table_in_a_loop";
    Low.Blocks.resize(Blocks);
    for (int I = 0; I < Blocks; ++I) {
      Low.Blocks[I].Id = I;
      Low.Blocks[I].StartAddr = Low.Entry + 0x40 * I;
      Low.Blocks[I].EndAddr = Low.Blocks[I].StartAddr + 0x40;
    }
    Low.Blocks[Entry].Succs = {Head};
    Low.Blocks[Head].Preds = {Entry, Reader};
    Low.Blocks[Head].Succs = {Again, Reader};
    Low.Blocks[Reader].Preds = {Head, Again};
    Low.Blocks[Reader].Succs = {Head, Exit};
    Low.Blocks[Exit].Preds = {Reader};
    Low.Blocks[Again].Preds = {Head};
    Low.Blocks[Again].Succs = {Reader};
    const auto Add = [&](int Block, NdOp Opcode, NdVar Output,
                         std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Output = Output;
      Op.Addr = Low.Blocks[Block].StartAddr + 4 * Low.Blocks[Block].Ops.size();
      Op.Seq = static_cast<int>(Low.Blocks[Block].Ops.size());
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Low.Blocks[Block].Ops.push_back(Op);
    };
    const auto Target = [&](int Block) {
      return NdVar::cst(Low.Blocks[Block].StartAddr, 8);
    };
    // The address of the next instruction and what the operand adds to it.
    const auto Set = [&](int Block, NdVar Held, int Temp) {
      const NdVar Formed = NdVar::tmp(Temp, 8);
      if (isAddressProvenance(Held.Provenance))
        Add(Block, NdOp::INT_ADD, Formed,
            {NdVar::address(Held.Offset + 0x1010, 8),
             NdVar::scalar(uint64_t{0} - 0x1010, 8)});
      else
        Add(Block, NdOp::COPY, Formed, {Held});
      Add(Block, NdOp::COPY, Register, {Formed});
    };
    Set(Entry, C.First, 0x100);
    if (C.BaseBeside) {
      const NdVar Beside = NdVar::reg(x86reg::R15, 8);
      Add(Entry, NdOp::COPY, Beside, {NdVar::address(Base, 8)});
      Add(Entry, NdOp::STORE, {}, {NdVar::address(Base + 0x5000, 8), Beside});
    }
    Add(Entry, NdOp::BRANCH, {}, {Target(Head)});
    const NdVar Stale = NdVar::tmp(0x108, 1), More = NdVar::tmp(0x110, 1);
    Add(Head, NdOp::INT_EQUAL, Stale, {Left, NdVar::scalar(7, 8)});
    Add(Head, NdOp::COND_BR, {}, {Target(Again), Stale});
    const NdVar Term = NdVar::tmp(0x120, 8), Inner = NdVar::tmp(0x128, 8),
                Address = NdVar::tmp(0x130, 8);
    const NdVar Distance = NdVar::scalar(C.Distance, 8);
    if (C.TwoTerms) {
      Add(Reader, NdOp::INT_ADD, Address, {Register, Distance});
    } else {
      Add(Reader, NdOp::INT_MULT, Term, {Count, NdVar::scalar(4, 8)});
      Add(Reader, NdOp::INT_ADD, Inner, {Register, Term});
      Add(Reader, NdOp::INT_ADD, Address, {Inner, Distance});
    }
    Add(Reader, NdOp::LOAD, Result, {Address});
    Add(Reader, NdOp::INT_SUB, Left, {Left, NdVar::scalar(1, 8)});
    Add(Reader, NdOp::INT_NOTEQUAL, More, {Left, NdVar::scalar(0, 8)});
    Add(Reader, NdOp::COND_BR, {}, {Target(Head), More});
    Add(Exit, NdOp::RETURN, {}, {Result});
    Set(Again, C.Second, 0x118);
    Add(Again, NdOp::BRANCH, {}, {Target(Reader)});
    if (C.DispatchTable) {
      JumpTable Dispatch;
      Dispatch.AnalysisOnly = true;
      Dispatch.InsnAddr = Low.Blocks[Reader].StartAddr;
      Dispatch.BaseAddr = Base + C.Distance - 8;
      Dispatch.HasBaseAddr = true;
      Dispatch.EntrySize = Dispatch.EntryStride = 4;
      Dispatch.StorageRanges.push_back({Base + C.Distance - 8, 4, 4, 16});
      Low.JumpTables.push_back(std::move(Dispatch));
    }
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto Med = Converter.convert(Low, Arch::X64, BinaryFormat::COFF);
    ASSERT_TRUE(verifyMedFunc(Med, "image-relative-table-in-a-loop"));
    const MedOp *Load = nullptr;
    for (const auto &Block : Med.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::LOAD)
          Load = &Op;
    ASSERT_NE(Load, nullptr);
    // The address the load reads through: the constant, or a sum with it.
    llvm::SmallVector<MedVar, 3> Read{Load->Inputs[0]};
    if (const MedOp *Sum = sumOf(Med, Load->Inputs[0]))
      Read.append(Sum->Inputs.begin(), Sum->Inputs.begin() + Sum->NumInputs);
    EXPECT_EQ(llvm::any_of(Read,
                           [&](const MedVar &Input) {
                             return Input.isConst() &&
                                    Input.ConstVal == Base + C.Distance &&
                                    isAddressProvenance(Input.Provenance);
                           }),
              C.Formed);
  }
}

TEST(MedConstantPropagation, AHandlerAndTheNormalPathCanCarryTheSamePage) {
  constexpr va_t Page = 0x140004000;
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x140000000;
  Image.PEHeaderBytes = 0x400;
  Segment Data;
  Data.Name = ".data";
  Data.VA = Page;
  Data.Size = Data.FileSz = 0x100;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.resize(Data.Size);
  Image.Segments.push_back(Data);
  Data.VA += 0x1000;
  Image.Segments.push_back(Data);
  const auto Fragment = NdVar::addressFragment(Page, 8);
  enum class Way {
    Same,
    Other,
    Number,
    Unmapped,
    Narrow,
    Table,
    Code,
    NextPage
  };
  for (Way Path : {Way::Same, Way::Other, Way::Number, Way::Unmapped,
                   Way::Narrow, Way::Table, Way::Code, Way::NextPage}) {
    SCOPED_TRACE(static_cast<int>(Path));
    Image.Segments.front().Flags =
        Path == Way::Code ? SegmentFlags::Readable | SegmentFlags::Executable
                          : Data.Flags;
    LowFunc Low;
    Low.Name = "page_after_handler";
    Low.Entry = Image.Base + 0x1000;
    Low.Blocks.resize(4);
    for (unsigned I = 0; I != Low.Blocks.size(); ++I) {
      auto &Block = Low.Blocks[I];
      Block.Id = I;
      Block.StartAddr = Low.Entry + 0x20 * Block.Id;
      Block.EndAddr = Block.StartAddr + 0x20;
    }
    Low.Blocks[0].Succs = {1};
    Low.Blocks[1].Preds = {0};
    Low.Blocks[0].ExceptionalSuccs.emplace_back(
        2, Low.Blocks[2].StartAddr, ExceptionalEdgeKind::SEHHandler);
    Low.Blocks[2].ExceptionalPreds.emplace_back(
        0, Low.Blocks[2].StartAddr, ExceptionalEdgeKind::SEHHandler);
    Low.Blocks[1].Succs = Low.Blocks[2].Succs = {3};
    Low.Blocks[3].Preds = {1, 2};
    const auto Add = [&](int B, NdOp Op, NdVar Result,
                         std::initializer_list<NdVar> Inputs) {
      auto &Block = Low.Blocks[B];
      LowOp I;
      I.Addr = Block.StartAddr + Block.Ops.size() * 4;
      I.Seq = 0;
      I.Opcode = Op;
      I.Output = Result;
      for (const auto &Input : Inputs)
        I.addInput(Input);
      Block.Ops.push_back(I);
    };
    const auto X19 = NdVar::reg(a64reg::X19, 8);
    const auto X0 = NdVar::reg(a64reg::X0, 8);
    const auto Address = NdVar::tmp(0x100, 8);
    Add(0, NdOp::CALL, {}, {NdVar::codeAddress(Low.Entry + 0x400, 8)});
    Add(1, NdOp::COPY, X19, {Fragment});
    Add(1, NdOp::BRANCH, {}, {NdVar::codeAddress(Low.Blocks[3].StartAddr, 8)});
    const auto Other = Path == Way::Number ? NdVar::scalar(Page, 8)
                       : Path == Way::Other
                           ? NdVar::addressFragment(Page + 0x1000, 8)
                           : Fragment;
    Add(2, NdOp::COPY, X19, {Other});
    Add(2, NdOp::BRANCH, {}, {NdVar::codeAddress(Low.Blocks[3].StartAddr, 8)});
    auto Operand = X19;
    if (Path == Way::Narrow) {
      const auto LowHalf = NdVar::tmp(0x108, 4);
      Operand = NdVar::tmp(0x110, 8);
      Add(3, NdOp::SUBBYTES, LowHalf, {X19, NdVar::scalar(0, 4)});
      Add(3, NdOp::INT_ZEXT, Operand, {LowHalf});
    }
    const auto Distance = Path == Way::Unmapped   ? 0x200
                          : Path == Way::NextPage ? 0x1060
                                                  : 0x60;
    Add(3, NdOp::INT_ADD, Address, {Operand, NdVar::scalar(Distance, 8)});
    Add(3, NdOp::LOAD, X0, {Address});
    Add(3, NdOp::RETURN, {}, {X0});
    if (Path == Way::Table) {
      JumpTable Table;
      Table.AnalysisOnly = true;
      Table.InsnAddr = Low.Entry;
      Table.StorageRanges.push_back({Page + 0x60, 8, 8, 1});
      Low.JumpTables.push_back(Table);
    }
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto Med = Converter.convert(Low, Image.Arch, Image.Format);
    ASSERT_TRUE(verifyMedFunc(Med, "handler-page"));
    size_t Loads = 0;
    for (const auto &B : Med.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::LOAD) {
          ++Loads;
          MedVar Base = Op.Inputs[0];
          if (const auto *Sum = sumOf(Med, Base);
              Sum && Sum->Opcode == NdOp::COPY)
            Base = Sum->Inputs[0];
          EXPECT_EQ(Base.isConst() && isExactAddressProvenance(Base.Provenance),
                    Path == Way::Same);
          if (Path == Way::Same && Base.isConst())
            EXPECT_EQ(Base.ConstVal, Page + 0x60);
        }
    EXPECT_EQ(Loads, 1u);
  }
}

TEST(MedConstantPropagation, AReaderLearnsWhatTheSolverWouldReplace) {
  // A fold that cannot wait for the operands to be replaced asks the solver,
  // which answers as it would rewrite and leaves the function alone.
  const auto Seed = MedVar::makeConst(
      0x123000, 8, ConstantAddressProvenance::DataAddress, 0x120000);
  const auto Named = [](const MedFunc &Func) {
    std::vector<std::pair<MedVar, MedVar>> Found;
    forEachInvariantConstant(Func,
                             [&](const MedVar &Value, const MedVar &Constant) {
                               Found.emplace_back(Value, Constant);
                             });
    return Found;
  };
  auto Func = loop(Seed);
  const auto Before = result(Func);
  const auto Found = Named(Func);
  EXPECT_EQ(result(Func), Before);
  EXPECT_FALSE(Before.isConst());
  EXPECT_TRUE(llvm::any_of(Found, [&](const auto &Fact) {
    return Fact.first == Before && Fact.second == Seed;
  }));
  EXPECT_TRUE(llvm::all_of(
      Found, [&](const auto &Fact) { return Fact.second == Seed; }));
  ASSERT_TRUE(propagateInvariantConstants(Func));
  EXPECT_EQ(result(Func), Seed);

  // Where it would replace nothing, it names nothing.
  auto Other = Seed;
  Other.ConstVal += 8;
  auto Varying = loop(Seed);
  block(Varying, 2).Ops.front().Inputs[0] = Other;
  EXPECT_TRUE(llvm::none_of(Named(Varying), [&](const auto &Fact) {
    return Fact.first == result(Varying);
  }));
  auto Unbounded = loop(Seed);
  block(Unbounded, 0).Succs.push_back(99);
  EXPECT_TRUE(Named(Unbounded).empty());

  // Propagation leaves a function that exceptions cross alone. A value there
  // still has one definition, and a join outside the blocks an exception
  // enters has every value that reaches it among its arguments.
  for (bool EntersTheJoin : {false, true}) {
    SCOPED_TRACE(EntersTheJoin);
    auto Guarded = loop(Seed);
    ExceptionalEdge Edge;
    Edge.BlockId = EntersTheJoin ? 1 : 3;
    block(Guarded, 2).ExceptionalSuccs.push_back(Edge);
    Edge.BlockId = 2;
    block(Guarded, EntersTheJoin ? 1 : 3).ExceptionalPreds.push_back(Edge);
    const auto Join = result(Guarded);
    EXPECT_EQ(llvm::any_of(Named(Guarded),
                           [&](const auto &Fact) {
                             return Fact.first == Join && Fact.second == Seed;
                           }),
              !EntersTheJoin);
    // The copy of the literal is named either way.
    EXPECT_TRUE(llvm::any_of(Named(Guarded), [&](const auto &Fact) {
      return Fact.first == variable(1) && Fact.second == Seed;
    }));
    EXPECT_FALSE(propagateInvariantConstants(Guarded));
    EXPECT_EQ(result(Guarded), Join);
  }
}

TEST(MedConstantPropagation, EntryCopiesAndWidthOriginsSurviveReordering) {
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    MedFunc Func;
    auto &B = Func.Blocks.emplace_back();
    B.Id = 0;
    auto Live = variable(1, 4);
    Live.Kind = MedVar::Reg;
    Live.SSAVer = 0;
    const auto Wide = variable(9, 4);
    const auto Copy = variable(3, 4);
    B.Ops = {operation(NdOp::COPY, Live, {Live}),
             operation(NdOp::INT_ZEXT, Wide, {MedVar::makeConst(7, 1)}),
             operation(NdOp::COPY, Copy, {Wide}),
             operation(NdOp::INT_ADD, variable(6, 4), {Live, Copy}),
             operation(NdOp::RETURN, {}, {Copy})};
    if (Reverse)
      std::swap(B.Ops[1], B.Ops[2]);

    std::vector<int> Reported;
    forEachInvariantConstant(Func, [&](const MedVar &V, const MedVar &Value) {
      EXPECT_EQ(Value, MedVar::makeConst(7, 4));
      Reported.push_back(V.Id);
    });
    EXPECT_EQ(Reported, (std::vector<int>{Copy.Id, Wide.Id}));
    ASSERT_TRUE(propagateInvariantConstants(Func));
    EXPECT_EQ(B.Ops[0].Inputs[0], Live);
    EXPECT_EQ(B.Ops[Reverse ? 1 : 2].Inputs[0], Wide);
    EXPECT_EQ(B.Ops[3].Inputs[0], Live);
    EXPECT_EQ(B.Ops[3].Inputs[1],
              MedVar::makeConst(7, 4, ConstantAddressProvenance::Scalar));
    EXPECT_EQ(B.Ops.back().Inputs[0], MedVar::makeConst(7, 4));
  }
}

TEST(MedConstantPropagation, ForwardCopiesRespectTheRemainingEdgeBudget) {
  MedFunc Func;
  Func.Blocks.resize(2);
  auto &Entry = Func.Blocks[0];
  auto &Exit = Func.Blocks[1];
  Entry.Id = 0;
  Exit.Id = 1;
  Exit.Preds = {Entry.Id};
  const auto Seed = MedVar::makeConst(7, 4);
  const auto Value = variable(2, 4);
  Entry.Ops = {operation(NdOp::COPY, Value, {Seed})};
  Exit.Ops = {operation(NdOp::RETURN, {}, {Value})};

  // Repeated edges to one destination still consume the scan budget.
  constexpr size_t Budget = neverd::limits::ir::
      kMedConstantPropagationPropagateInvariantConstantsBudget;
  Entry.Succs.assign(Budget - 1, Exit.Id);
  EXPECT_FALSE(propagateInvariantConstants(Func));
  EXPECT_EQ(Exit.Ops.back().Inputs[0], Value);
  Entry.Succs = {Exit.Id, -1};
  EXPECT_FALSE(propagateInvariantConstants(Func));
  EXPECT_EQ(Exit.Ops.back().Inputs[0], Value);
  Entry.Succs = {Exit.Id};
  ASSERT_TRUE(propagateInvariantConstants(Func));
  EXPECT_EQ(Exit.Ops.back().Inputs[0], Seed);
}

TEST(MedConstantPropagation, BudgetExhaustionLeavesAllOperandsUnchanged) {
  auto Func = loop(MedVar::makeConst(73, 8));
  for (int I = 10; I < 65546; ++I)
    block(Func, 0).Ops.push_back(
        operation(NdOp::COPY, variable(I), {variable(1)}));
  EXPECT_FALSE(propagateInvariantConstants(Func));
  EXPECT_EQ(result(Func), variable(2));
  EXPECT_EQ(block(Func, 0).Ops.back().Inputs[0], variable(1));
}

TEST(MedConstantPropagation,
     FullSsaIdentityKeepsMaximumIdsAndVersionsDistinct) {
  MedFunc Func;
  Func.Blocks.resize(1);
  auto &Block = Func.Blocks.front();
  Block.Id = 0;
  auto A = variable(std::numeric_limits<int>::max());
  A.Kind = MedVar::Temp;
  A.SSAVer = std::numeric_limits<int>::max();
  auto B = A;
  B.Kind = MedVar::Reg;
  auto C = B;
  --C.SSAVer;
  auto Unknown = variable(-1);
  Unknown.Kind = MedVar::Temp;
  Unknown.SSAVer = -1;
  Block.Ops = {operation(NdOp::COPY, A, {MedVar::makeConst(7, 8)}),
               operation(NdOp::COPY, B, {MedVar::makeConst(11, 8)}),
               operation(NdOp::COPY, C, {MedVar::makeConst(13, 8)}),
               operation(NdOp::INT_ADD, variable(10), {A, B}),
               operation(NdOp::INT_ADD, variable(11), {Unknown, C}),
               operation(NdOp::RETURN, {}, {C})};
  ASSERT_TRUE(propagateInvariantConstants(Func));
  EXPECT_EQ(Block.Ops[3].Inputs[0],
            MedVar::makeConst(7, 8, ConstantAddressProvenance::Scalar));
  EXPECT_EQ(Block.Ops[3].Inputs[1],
            MedVar::makeConst(11, 8, ConstantAddressProvenance::Scalar));
  EXPECT_EQ(Block.Ops[4].Inputs[0], Unknown);
  EXPECT_EQ(Block.Ops[4].Inputs[1],
            MedVar::makeConst(13, 8, ConstantAddressProvenance::Scalar));
  EXPECT_EQ(Block.Ops.back().Inputs[0], MedVar::makeConst(13, 8));
}

TEST(MedConstantPropagation, ReverseWidthChainsFitTheLinearWorkBudget) {
  for (const int Count : {600, 2000}) {
    SCOPED_TRACE(Count);
    MedFunc Func;
    Func.Blocks.resize(1);
    auto &Block = Func.Blocks.front();
    Block.Id = 0;
    for (int Id = Count; Id >= 0; --Id)
      Block.Ops.push_back(operation(
          Id == Count ? NdOp::INT_ZEXT : NdOp::COPY, variable(Id, 4),
          {Id == Count ? MedVar::makeConst(7, 1) : variable(Id + 1, 4)}));
    Block.Ops.push_back(operation(NdOp::RETURN, {}, {variable(0, 4)}));
    const auto Original = Block.Ops;
    ASSERT_TRUE(propagateInvariantConstants(Func));
    EXPECT_EQ(Block.Ops.back().Inputs[0], MedVar::makeConst(7, 4));
    // The return can use the constant, but each copy keeps its width origin.
    for (size_t I = 0; I + 1 < Block.Ops.size(); ++I)
      EXPECT_EQ(Block.Ops[I].Inputs[0], Original[I].Inputs[0]);
  }
}

TEST(MedConstantPropagation, AByteOffsetCannotWrapIntoTheInput) {
  for (uint64_t Offset : {uint64_t{7}, uint64_t{8}, UINT64_MAX}) {
    SCOPED_TRACE(Offset);
    MedFunc F;
    auto &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.Ops = {
        operation(NdOp::SUBBYTES, variable(1, 2),
                  {MedVar::makeConst(0x1234, 8), MedVar::makeConst(Offset, 8)}),
        operation(NdOp::RETURN, {}, {variable(1, 2)})};
    EXPECT_FALSE(propagateInvariantConstants(F));
    EXPECT_EQ(B.Ops.back().Inputs[0], variable(1, 2));
  }
}

TEST(MedConstantPropagation, WidthOriginsSurviveCyclesAndStayLocalToTheirUses) {
  for (auto View : {NdOp::INT_ZEXT, NdOp::INT_SEXT, NdOp::SUBBYTES})
    for (bool ReverseBlocks : {false, true})
      for (bool ReverseArguments : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << unsigned(View) << ':' << ReverseBlocks << ':'
                     << ReverseArguments);
        const auto Value = MedVar::makeConst(7, 4);
        auto Func = loop(Value);
        auto &Seed = block(Func, 0).Ops.front();
        Seed =
            operation(View, variable(1, 4),
                      {MedVar::makeConst(7, View == NdOp::SUBBYTES ? 8 : 1)});
        if (View == NdOp::SUBBYTES)
          Seed.addInput(MedVar::makeConst(0, 1));
        auto &Exit = block(Func, 3);
        Exit.Ops = {
            operation(NdOp::COPY, variable(10, 4), {Value}),
            operation(NdOp::COPY, variable(11, 4), {variable(2, 4)}),
            operation(NdOp::CALL, {}, {variable(11, 4), variable(10, 4)}),
            operation(NdOp::INT_ADD, variable(12, 4), {variable(11, 4), Value}),
            operation(NdOp::STORE, {}, {variable(99), variable(11, 4)}),
            operation(NdOp::RETURN, {}, {variable(11, 4)})};
        auto &Arguments = block(Func, 1).Phis.front().Args;
        if (ReverseArguments)
          std::reverse(Arguments.begin(), Arguments.end());
        if (ReverseBlocks)
          std::reverse(Func.Blocks.begin(), Func.Blocks.end());
        ASSERT_TRUE(propagateInvariantConstants(Func));
        const auto &Ops = block(Func, 3).Ops;
        EXPECT_EQ(Ops[1].Inputs[0], variable(2, 4));
        EXPECT_EQ(Ops[2].Inputs[0], variable(11, 4));
        EXPECT_EQ(Ops[2].Inputs[1], Value);
        EXPECT_EQ(Ops[3].Inputs[0],
                  MedVar::makeConst(7, 4, ConstantAddressProvenance::Scalar));
        EXPECT_EQ(Ops[4].Inputs[0], variable(99));
        EXPECT_EQ(Ops[4].Inputs[1], Value);
        EXPECT_EQ(Ops[5].Inputs[0], Value);
      }
}

TEST(MedConstantPropagation,
     WidthOriginWorkExhaustionLeavesEveryOperandIntact) {
  // All PHIs are complete and agree on the seed. The larger join fits the
  // definition cap and value solver, but its width-origin use edges exhaust
  // the remaining shared work budget before any operands may be replaced.
  for (int Fanout : {8, 512}) {
    SCOPED_TRACE(Fanout);
    MedFunc Func;
    Func.Blocks.resize(Fanout + 2);
    for (int Id = 0; Id < Fanout + 2; ++Id)
      Func.Blocks[Id].Id = Id;
    auto &Entry = Func.Blocks.front();
    Entry.Ops.push_back(
        operation(NdOp::INT_ZEXT, variable(0, 4), {MedVar::makeConst(7, 1)}));
    auto &Join = Func.Blocks.back();
    for (int Id = 1; Id <= Fanout; ++Id) {
      Entry.Succs.push_back(Id);
      Func.Blocks[Id].Preds = {0};
      Func.Blocks[Id].Succs = {Join.Id};
      Join.Preds.push_back(Id);
    }
    for (int Id = 1; Id <= Fanout; ++Id) {
      PhiNode Phi;
      Phi.Output = variable(Id, 4);
      for (int Pred : Join.Preds)
        Phi.Args.emplace_back(Pred, variable(0, 4));
      Join.Phis.push_back(std::move(Phi));
    }
    Join.Ops.push_back(operation(NdOp::RETURN, {}, {variable(1, 4)}));
    const auto Original = Func;
    const bool Complete = Fanout == 8;
    EXPECT_EQ(propagateInvariantConstants(Func), Complete);
    EXPECT_EQ(Join.Ops.back().Inputs[0],
              Complete ? MedVar::makeConst(7, 4) : variable(1, 4));
    if (!Complete)
      for (size_t B = 0; B < Func.Blocks.size(); ++B) {
        const auto &Before = Original.Blocks[B];
        const auto &After = Func.Blocks[B];
        for (size_t I = 0; I < After.Phis.size(); ++I)
          EXPECT_EQ(After.Phis[I].Args, Before.Phis[I].Args);
        for (size_t I = 0; I < After.Ops.size(); ++I)
          EXPECT_EQ(After.Ops[I].Inputs, Before.Ops[I].Inputs);
      }
  }
}

TEST(MedConstantPropagation,
     LowConversionPreservesOneValueAcrossLoopDefinitions) {
  for (auto Architecture : {Arch::AArch64, Arch::X64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF}) {
      const auto &TRI = getTargetRegInfo(Architecture);
      const auto Held = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
      const auto Anchor = NdVar::reg(TRI.IntParamRegs[1], TRI.PointerSize);
      const auto Count = NdVar::reg(TRI.IntParamRegs[2], TRI.PointerSize);
      const auto Condition = NdVar::tmp(0, 1);
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "invariant_loop_return";
      Low.Blocks.resize(4);
      for (int I = 0; I < 4; ++I) {
        Low.Blocks[I].Id = I;
        Low.Blocks[I].StartAddr = 0x1000 + 4 * I;
        Low.Blocks[I].EndAddr = Low.Blocks[I].StartAddr + 4;
      }
      Low.Blocks[0].Succs = {1};
      Low.Blocks[1].Preds = {0, 2};
      Low.Blocks[1].Succs = {2, 3};
      Low.Blocks[2].Preds = {1};
      Low.Blocks[2].Succs = {1};
      Low.Blocks[3].Preds = {1};
      auto Add = [&](int Block, NdOp Opcode, NdVar Output,
                     std::initializer_list<NdVar> Inputs) {
        LowOp Op;
        Op.Opcode = Opcode;
        Op.Output = Output;
        Op.Addr = Low.Blocks[Block].StartAddr;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        Low.Blocks[Block].Ops.push_back(Op);
      };
      Add(0, NdOp::COPY, Held, {NdVar::cst(73, TRI.PointerSize)});
      Add(0, NdOp::COPY, Anchor, {Held});
      Add(0, NdOp::BRANCH, {}, {NdVar::cst(0x1004, TRI.PointerSize)});
      Add(1, NdOp::INT_EQUAL, Condition,
          {Count, NdVar::cst(0, TRI.PointerSize)});
      Add(1, NdOp::COND_BR, {},
          {NdVar::cst(0x100c, TRI.PointerSize), Condition});
      Add(2, NdOp::INT_SUB, Count, {Count, NdVar::cst(1, TRI.PointerSize)});
      Add(2, NdOp::COPY, Held, {Anchor});
      Add(2, NdOp::BRANCH, {}, {NdVar::cst(0x1004, TRI.PointerSize)});
      Add(3, NdOp::RETURN, {}, {Held});
      auto Med = LowToMedConverter().convert(Low, Architecture, Format);
      ASSERT_TRUE(verifyMedFunc(Med, "invariant-loop-return"));
      const auto &Return = Med.Blocks.back().Ops.back();
      ASSERT_EQ(Return.Opcode, NdOp::RETURN);
      ASSERT_EQ(Return.NumInputs, 1U);
      EXPECT_EQ(Return.Inputs[0], MedVar::makeConst(73, TRI.PointerSize));
    }
}

TEST(MedConstantPropagation,
     DefaultWordAbsorptionRequiresTheSameSSAValueAndWidth) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (auto Outer : {NdOp::INT_AND, NdOp::INT_OR})
        for (bool Reverse : {false, true})
          for (unsigned Mutation = 0; Mutation < 3; ++Mutation) {
            SCOPED_TRACE(testing::Message()
                         << unsigned(Architecture) << ':' << unsigned(Format)
                         << ':' << unsigned(Outer) << ':' << Reverse << ':'
                         << Mutation);
            const auto &TRI = getTargetRegInfo(Architecture);
            const auto Width = TRI.PointerSize;
            const auto Arguments = TRI.integerArgumentLayout(Format).Registers;
            const auto Input = NdVar::reg(Arguments.empty() ? TRI.IntReturnReg
                                                            : Arguments.front(),
                                          Width);
            const auto Result = NdVar::reg(TRI.IntReturnReg, Width);
            LowFunc Low;
            Low.Entry = 0x1000;
            Low.Name = "word_absorption";
            Low.Blocks.resize(1);
            auto &Block = Low.Blocks.front();
            Block.Id = 0;
            Block.StartAddr = Low.Entry;
            Block.EndAddr = Low.Entry + 4;
            const auto Add = [&](NdOp Opcode, NdVar Output,
                                 std::initializer_list<NdVar> Inputs) {
              LowOp Op;
              Op.Opcode = Opcode;
              Op.Output = Output;
              Op.Addr = Low.Entry;
              for (const auto &Value : Inputs)
                Op.addInput(Value);
              Block.Ops.push_back(Op);
            };
            const auto Other = NdVar::tmp(0, Width);
            const auto Nested = NdVar::tmp(1, Width);
            Add(NdOp::INT_ADD, Other, {Input, Input});
            Add(Outer == NdOp::INT_AND ? NdOp::INT_OR : NdOp::INT_AND, Nested,
                {Reverse ? Other : Input, Reverse ? Input : Other});
            auto NestedOperand = Nested;
            if (Mutation == 1)
              Add(NdOp::INT_XOR, Input, {Input, NdVar::cst(0x55, Width)});
            if (Mutation == 2) {
              const auto Narrow = NdVar::tmp(2, Width / 2);
              NestedOperand = NdVar::tmp(3, Width);
              Add(NdOp::SUBBYTES, Narrow, {Nested, NdVar::cst(0, Width)});
              Add(NdOp::INT_ZEXT, NestedOperand, {Narrow});
            }
            Add(Outer, Result,
                {Reverse ? Input : NestedOperand,
                 Reverse ? NestedOperand : Input});
            Add(NdOp::RETURN, {}, {Result});
            const auto Med =
                LowToMedConverter().convert(Low, Architecture, Format);
            ASSERT_TRUE(verifyMedFunc(Med, "default-word-absorption"));
            bool RetainsOuter = false;
            for (const auto &B : Med.Blocks)
              for (const auto &Op : B.Ops)
                if (!Op.Dead)
                  RetainsOuter |= Op.Opcode == Outer;
            EXPECT_EQ(RetainsOuter, Mutation != 0);
          }
}

void checkUnaryPairs(bool Negation) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (uint16_t Width : {1, 2, 4, 8, 16})
        for (unsigned Depth : {2u, 3u, 4u})
          for (unsigned Barrier : {0u, 1u}) {
            if (Barrier && Depth != 2)
              continue;
            SCOPED_TRACE(testing::Message()
                         << unsigned(Architecture) << ':' << unsigned(Format)
                         << ':' << Width << ':' << Depth << ':' << Barrier);
            const auto &TRI = getTargetRegInfo(Architecture);
            const auto Registers = TRI.integerArgumentLayout(Format).Registers;
            const auto Address = NdVar::reg(
                Registers.empty() ? TRI.IntReturnReg : Registers.front(),
                TRI.PointerSize);
            LowFunc Low;
            Low.Entry = 0x1000;
            Low.Name = Negation ? "negation_chain" : "complement_chain";
            Low.Blocks.resize(1);
            auto &Block = Low.Blocks.front();
            Block.Id = 0;
            Block.StartAddr = Low.Entry;
            Block.EndAddr = Low.Entry + 4;
            const auto Add = [&](NdOp Opcode, NdVar Output,
                                 std::initializer_list<NdVar> Inputs) {
              LowOp Op;
              Op.Opcode = Opcode;
              Op.Output = Output;
              Op.Addr = Low.Entry;
              for (const auto &Input : Inputs)
                Op.addInput(Input);
              Block.Ops.push_back(Op);
            };
            auto Value = NdVar::tmp(0, Width);
            Add(NdOp::LOAD, Value, {Address});
            for (unsigned I = 0; I < Depth; ++I) {
              const auto Next = NdVar::tmp(I + 1, Width);
              // Retain the operation width even beyond a host word. The
              // two complement spellings have the same bit semantics.
              Add(Negation
                      ? NdOp::INT_NEG2
                      : (I % 2 || Width > sizeof(uint64_t) ? NdOp::INT_NOT
                                                           : NdOp::INT_NEGATE),
                  Next, {Value});
              Value = Next;
              if (Barrier && I == 0) {
                const auto Narrow = NdVar::tmp(20, Width / 2);
                const auto Extended = NdVar::tmp(21, Width);
                if (Width > 1) {
                  Add(NdOp::SUBBYTES, Narrow,
                      {Value, NdVar::cst(0, TRI.PointerSize)});
                  Add(NdOp::INT_ZEXT, Extended, {Narrow});
                } else {
                  Add(NdOp::INT_AND, Extended,
                      {Value, NdVar::scalar(0x7f, Width)});
                }
                Value = Extended;
              }
            }
            Add(NdOp::STORE, {}, {Address, Value});
            Add(NdOp::RETURN, {}, {NdVar::cst(0, TRI.PointerSize)});
            const auto Med =
                LowToMedConverter().convert(Low, Architecture, Format);
            ASSERT_TRUE(verifyMedFunc(Med, "complement-chain"));
            unsigned UnaryOps = 0, Loads = 0, Stores = 0;
            std::vector<MedVar> Values;
            for (const auto &B : Med.Blocks)
              for (const auto &Op : B.Ops) {
                if (Op.Dead)
                  continue;
                Loads += Op.Opcode == NdOp::LOAD;
                Stores += Op.Opcode == NdOp::STORE;
                if (Op.Opcode == NdOp::STORE)
                  Values.push_back(Op.Inputs[1]);
              }
            // RISC conversion need not run the late flags DCE. Check the
            // expression actually stored, not unconsumed pure producers.
            std::set<std::tuple<int, int, int>> Seen;
            while (!Values.empty()) {
              const auto Value = Values.back();
              Values.pop_back();
              if (Value.isConst() || Value.Id < 0 ||
                  !Seen.emplace(Value.Kind, Value.Id, Value.SSAVer).second)
                continue;
              for (const auto &B : Med.Blocks)
                for (const auto &Op : B.Ops)
                  if (!Op.Dead && Op.Output == Value &&
                      Op.Output.Size == Value.Size) {
                    UnaryOps += Negation ? Op.Opcode == NdOp::INT_NEG2
                                         : (Op.Opcode == NdOp::INT_NOT ||
                                            Op.Opcode == NdOp::INT_NEGATE);
                    Values.insert(Values.end(), Op.Inputs.begin(),
                                  Op.Inputs.begin() + Op.NumInputs);
                  }
            }
            EXPECT_EQ(UnaryOps, Barrier ? 2u : Depth % 2);
            EXPECT_EQ(Loads, 1u);
            EXPECT_EQ(Stores, 1u);
          }
}
TEST(MedConstantPropagation,
     DefaultComplementsCancelWithoutLosingWidthOrMemoryEffects) {
  checkUnaryPairs(false);
}
TEST(MedConstantPropagation,
     DefaultNegationsCancelWithoutLosingWidthOrMemoryEffects) {
  checkUnaryPairs(true);
}

void checkUnaryAddressPairs(bool Negation, bool Mixed = false) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (bool Redefine : {false, true}) {
        SCOPED_TRACE(testing::Message() << unsigned(Architecture) << ':'
                                        << unsigned(Format) << ':' << Redefine);
        const auto &TRI = getTargetRegInfo(Architecture);
        const auto Width = TRI.PointerSize;
        const auto Register = NdVar::reg(TRI.IntReturnReg, Width);
        const auto First = NdVar::tmp(0, Width);
        const auto Last = NdVar::tmp(1, Width);
        const auto Address = NdVar::codeAddress(0x120020, Width, 0x120000);
        LowFunc Low;
        Low.Entry = 0x1000;
        Low.Name = Negation ? "negation_identity" : "complement_identity";
        Low.Blocks.resize(1);
        auto &Block = Low.Blocks.front();
        Block.Id = 0;
        Block.StartAddr = Low.Entry;
        Block.EndAddr = Low.Entry + 4;
        const auto Add = [&](NdOp Opcode, NdVar Output,
                             std::initializer_list<NdVar> Inputs) {
          LowOp Op;
          Op.Opcode = Opcode;
          Op.Output = Output;
          Op.Addr = Low.Entry;
          for (const auto &Input : Inputs)
            Op.addInput(Input);
          Block.Ops.push_back(Op);
        };
        Add(Negation ? NdOp::INT_NEG2 : NdOp::INT_NOT, First, {Address});
        Add(NdOp::COPY, Register, {First});
        if (Redefine)
          Add(NdOp::INT_XOR, Register, {Register, NdVar::scalar(0x55, Width)});
        Add(Negation != Mixed ? NdOp::INT_NEG2 : NdOp::INT_NEGATE, Last,
            {Register});
        Add(NdOp::RETURN, {}, {Last});
        const auto Med = LowToMedConverter().convert(Low, Architecture, Format);
        ASSERT_TRUE(verifyMedFunc(Med, "complement-identity"));
        const auto &Return = Med.Blocks.front().Ops.back();
        ASSERT_EQ(Return.Opcode, NdOp::RETURN);
        ASSERT_EQ(Return.NumInputs, 1u);
        if (!Redefine && !Mixed) {
          EXPECT_EQ(Return.Inputs[0],
                    MedVar::makeConst(Address.Offset, Width, Address.Provenance,
                                      Address.AddressOwnerVA));
        } else {
          // A changed SSA value or a different unary operation cannot
          // recover the original code-address identity.
          EXPECT_NE(Return.Inputs[0],
                    MedVar::makeConst(Address.Offset, Width, Address.Provenance,
                                      Address.AddressOwnerVA));
          if (!Mixed)
            EXPECT_FALSE(Return.Inputs[0].isConst());
        }
      }
}
TEST(MedConstantPropagation, ComplementPairsKeepAddressOriginsAndSSAChanges) {
  checkUnaryAddressPairs(false);
}
TEST(MedConstantPropagation, NegationPairsKeepAddressOriginsAndSSAChanges) {
  checkUnaryAddressPairs(true);
}

TEST(MedConstantPropagation, NegationAndComplementDoNotCancelEachOther) {
  checkUnaryAddressPairs(false, true);
  checkUnaryAddressPairs(true, true);
}

TEST(MedConstantPropagation, AnnihilatingMaskKeepsMemoryEffectsAndProvenance) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
      for (bool Reverse : {false, true})
        for (bool CopyMask : {false, true})
          for (auto Provenance : {ConstantAddressProvenance::Scalar,
                                  ConstantAddressProvenance::DataAddress}) {
            SCOPED_TRACE(testing::Message()
                         << unsigned(Architecture) << ':' << unsigned(Format)
                         << ':' << Reverse << ':' << CopyMask << ':'
                         << unsigned(Provenance));
            const auto &TRI = getTargetRegInfo(Architecture);
            const auto Width = TRI.PointerSize;
            const auto Address = NdVar::reg(TRI.IntParamRegs.front(), Width);
            const auto Loaded = NdVar::tmp(0, Width);
            const auto Result = NdVar::reg(TRI.IntReturnReg, Width);
            auto Mask = NdVar::cst(0, Width);
            Mask.Provenance = Provenance;
            LowFunc Low;
            Low.Entry = 0x1000;
            Low.Name = "annihilating_mask";
            Low.Blocks.resize(1);
            auto &Block = Low.Blocks.front();
            Block.Id = 0;
            Block.StartAddr = Low.Entry;
            Block.EndAddr = Low.Entry + 4;
            const auto Add = [&](NdOp Opcode, NdVar Output,
                                 std::initializer_list<NdVar> Inputs) {
              LowOp Op;
              Op.Opcode = Opcode;
              Op.Output = Output;
              Op.Addr = Low.Entry;
              for (const auto &Value : Inputs)
                Op.addInput(Value);
              Block.Ops.push_back(Op);
            };
            Add(NdOp::LOAD, Loaded, {Address});
            Block.Ops.back().MemoryOrdering = NdMemoryOrdering::Acquire;
            if (CopyMask) {
              const auto Temporary = NdVar::tmp(1, Width);
              Add(NdOp::COPY, Temporary, {Mask});
              Mask = Temporary;
            }
            Add(NdOp::INT_AND, Result,
                {Reverse ? Mask : Loaded, Reverse ? Loaded : Mask});
            Add(NdOp::STORE, {}, {Address, Result});
            Add(NdOp::RETURN, {}, {NdVar::cst(0, Width)});
            const auto Med =
                LowToMedConverter().convert(Low, Architecture, Format);
            ASSERT_TRUE(verifyMedFunc(Med, "annihilating-mask"));
            const auto &Ops = Med.Blocks.front().Ops;
            const auto Store =
                std::find_if(Ops.begin(), Ops.end(), [](const MedOp &Op) {
                  return Op.Opcode == NdOp::STORE;
                });
            ASSERT_NE(Store, Ops.end());
            const MedVar *Stored = &Store->Inputs[1];
            // A fold can leave one named COPY until the next substitution
            // phase. Its scalar result must no longer depend on the load.
            if (!Stored->isConst())
              for (const auto &Op : Ops)
                if (Op.Output == *Stored && Op.Opcode == NdOp::COPY &&
                    Op.NumInputs == 1 && Op.Output.Size == Op.Inputs[0].Size) {
                  Stored = &Op.Inputs[0];
                  break;
                }
            EXPECT_EQ(Stored->isConst(),
                      Provenance == ConstantAddressProvenance::Scalar);
            if (Stored->isConst()) {
              EXPECT_EQ(Stored->ConstVal, 0U);
              EXPECT_EQ(Stored->Size, Width);
              EXPECT_EQ(Stored->Provenance, ConstantAddressProvenance::Scalar);
            }
            EXPECT_TRUE(
                std::any_of(Ops.begin(), Ops.end(), [](const MedOp &Op) {
                  return Op.Opcode == NdOp::LOAD &&
                         Op.MemoryOrdering == NdMemoryOrdering::Acquire;
                }));
          }
}
TEST(MedConstantPropagation, ABranchClearsNoBitsOfAFunctionsAddress) {
  // PowerPC and RISC-V clear the lowest bits of a register that they branch
  // to. A function has none there, so what is left is still its address.
  constexpr va_t Function = 0x20000, Import = 0x30000, Data = 0x40000;
  struct Case {
    const char *Name;
    Arch Machine;
    va_t Address;
    uint64_t Cleared;
    bool StaysAddress;
    bool MaskFirst = false;
    ConstantAddressProvenance Provenance = ConstantAddressProvenance::Address;
  };
  const Case Cases[] = {
      {"PowerPC", Arch::PPC32, Function, 3, true},
      {"64-bit PowerPC", Arch::PPC64LE, Function, 3, true},
      {"RISC-V", Arch::RISCV64, Function, 1, true},
      {"the mask in front", Arch::PPC32, Function, 3, true, true},
      {"what the linker says is code", Arch::PPC32, Function, 3, true, false,
       ConstantAddressProvenance::CodeAddress},
      {"an import", Arch::PPC32, Import, 3, true},
      // A rebuilt function can begin at any word.
      {"more bits than a branch clears", Arch::PPC32, Function, 7, false},
      {"two bits on RISC-V", Arch::RISCV64, Function, 3, false},
      {"a place where no function begins", Arch::PPC32, Function + 8, 3, false},
      {"data", Arch::PPC32, Data, 3, false},
      // The lowest bit says which instruction set a function has.
      {"ARM", Arch::ARM, Function, 1, false},
      {"a machine whose branches clear nothing", Arch::AArch64, Function, 3,
       false},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(C.Name);
    const auto &TRI = getTargetRegInfo(C.Machine);
    const uint16_t Width = TRI.PointerSize;
    BinaryImage Image;
    Image.Arch = C.Machine;
    Image.Bits = Width == 8 ? Bitness::Bits64 : Bitness::Bits32;
    Image.Format = BinaryFormat::ELF;
    for (const auto &[Start, Flags] :
         {std::pair(Function,
                    SegmentFlags::Readable | SegmentFlags::Executable),
          std::pair(Data, SegmentFlags::Readable | SegmentFlags::Writable)}) {
      Segment Seg;
      Seg.VA = Start;
      Seg.Size = Seg.FileSz = 0x1000;
      Seg.Flags = Flags;
      Seg.Data.assign(Seg.Size, 0);
      Image.Segments.push_back(std::move(Seg));
    }
    Image.VerifiedFunctionEntries.insert(Function);
    Image.Imports.emplace_back();
    Image.Imports.back().Name = "imported";
    Image.Imports.back().IATAddr = Import;

    const auto Target = NdVar::reg(TRI.IntReturnReg, Width);
    auto Address = NdVar::address(C.Address, Width);
    Address.Provenance = C.Provenance;
    const auto Mask = NdVar::scalar(
        Width == 8 ? ~C.Cleared : uint64_t(uint32_t(~C.Cleared)), Width);
    LowFunc Low;
    Low.Entry = Function;
    Low.Name = "cleared_bits";
    Low.Blocks.resize(1);
    auto &Block = Low.Blocks.front();
    Block.Id = 0;
    Block.StartAddr = Low.Entry;
    Block.EndAddr = Low.Entry + 4;
    const auto Add = [&](NdOp Opcode, NdVar Output,
                         std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Opcode = Opcode;
      Op.Output = Output;
      Op.Addr = Low.Entry;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Block.Ops.push_back(Op);
    };
    Add(NdOp::INT_AND, Target,
        {C.MaskFirst ? Mask : Address, C.MaskFirst ? Address : Mask});
    Add(NdOp::STORE, {}, {NdVar::address(Data + 0x100, Width), Target});
    Add(NdOp::RETURN, {}, {});
    LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto Med = Converter.convert(Low, C.Machine, BinaryFormat::ELF);
    ASSERT_TRUE(verifyMedFunc(Med, "cleared-bits"));
    const auto &Ops = Med.Blocks.front().Ops;
    const auto Store = llvm::find_if(
        Ops, [](const MedOp &Op) { return Op.Opcode == NdOp::STORE; });
    ASSERT_NE(Store, Ops.end());
    const MedVar *Stored = &Store->Inputs[1];
    for (const auto &Op : Ops)
      if (!Stored->isConst() && Op.Output == *Stored &&
          Op.Opcode == NdOp::COPY) {
        Stored = &Op.Inputs[0];
        break;
      }
    EXPECT_EQ(Stored->isConst(), C.StaysAddress);
    if (Stored->isConst()) {
      EXPECT_EQ(Stored->ConstVal, C.Address);
      EXPECT_TRUE(isAddressProvenance(Stored->Provenance));
    } else {
      // The arithmetic stays, on the address that the rebuilt image has.
      EXPECT_TRUE(llvm::any_of(
          Ops, [](const MedOp &Op) { return Op.Opcode == NdOp::INT_AND; }));
    }
  }
}

void checkStoredView(NdOp View, NdVar Input, uint16_t Width,
                     std::optional<uint64_t> Expected, uint16_t Offset = 0) {
  LowFunc Low;
  Low.Name = "stored_view";
  Low.Entry = 0x1000;
  auto &Block = Low.Blocks.emplace_back();
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  Block.EndAddr = Low.Entry + 4;
  const auto Add = [&](NdOp Opcode, NdVar Out,
                       std::initializer_list<NdVar> Inputs) {
    auto &Op = Block.Ops.emplace_back();
    Op.Opcode = Opcode;
    Op.Addr = Low.Entry;
    Op.Output = Out;
    for (const auto &Operand : Inputs)
      Op.addInput(Operand);
  };
  const auto Word = NdVar::tmp(0, Input.Size);
  const auto Result = NdVar::tmp(8, Width);
  if (View == NdOp::SUBBYTES &&
      Input.Provenance == ConstantAddressProvenance::Scalar)
    Add(NdOp::INT_ADD, Word, {Input, NdVar::scalar(-0x800, Input.Size)});
  else
    Add(NdOp::COPY, Word, {Input});
  if (View == NdOp::SUBBYTES)
    Add(View, Result, {Word, NdVar::cst(Offset, 4)});
  else
    Add(View, Result, {Word});
  Add(NdOp::STORE, {}, {NdVar::reg(mipsreg::A0, 8), Result});
  Add(NdOp::RETURN, {}, {});
  const auto Med =
      LowToMedConverter().convert(Low, Arch::MIPS64, BinaryFormat::ELF);
  ASSERT_TRUE(verifyMedFunc(Med, "stored-view"));
  const auto &Ops = Med.Blocks.front().Ops;
  const auto Store = llvm::find_if(
      Ops, [](const MedOp &Op) { return Op.Opcode == NdOp::STORE; });
  ASSERT_NE(Store, Ops.end());
  MedVar Stored = Store->Inputs[1];
  for (const auto &Op : Ops)
    if (!Stored.isConst() && Op.Output == Stored && Op.Opcode == NdOp::COPY) {
      Stored = Op.Inputs[0];
      break;
    }
  ASSERT_EQ(Stored.isConst(), Expected.has_value());
  EXPECT_EQ(
      llvm::any_of(Ops, [View](const MedOp &Op) { return Op.Opcode == View; }),
      !Expected);
  if (Expected) {
    EXPECT_EQ(Stored.ConstVal, *Expected);
    EXPECT_EQ(Stored.Size, Width);
    EXPECT_FALSE(isAddressProvenance(Stored.Provenance));
    if (View == NdOp::SUBBYTES)
      EXPECT_EQ(Stored.Provenance, ConstantAddressProvenance::Scalar);
  }
}

TEST(MedConstantPropagation, BytesOfAFoldedSumKeepTheirValueAndRole) {
  // The invariant solver runs before arithmetic folding. A word read of
  // the result of a 64-bit sum must see the same number as a direct read.
  struct Case {
    const char *Name;
    NdVar Input;
    uint16_t Offset, Width;
    std::optional<uint64_t> Expected;
  };
  const Case Cases[] = {
      {"low word", NdVar::scalar(0xE000, 8), 0, 4, 0xD800},
      {"interior", NdVar::scalar(0x123456789ABCDEF0, 8), 3, 2, 0x789A},
      {"last byte", NdVar::scalar(0, 8), 7, 1, 0xFF},
      {"address", NdVar::address(0xE000, 8), 0, 4, std::nullopt},
      {"address part", NdVar::addressFragment(0xE000, 8), 2, 2, std::nullopt},
  };
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.Name);
    checkStoredView(NdOp::SUBBYTES, C.Input, C.Width, C.Expected, C.Offset);
  }
}

TEST(MedConstantPropagation, ANumberWidenedByItsSignIsANumber) {
  // addiu v0,zero,N of a MIPS64 program: a 32-bit sum and its sign extension.
  struct Case {
    const char *Name;
    uint64_t Narrow;
    uint16_t NarrowBytes, WideBytes;
    std::optional<uint64_t> Wide;
    ConstantAddressProvenance Provenance = ConstantAddressProvenance::Scalar;
  };
  const Case Cases[] = {
      {"seven", 7, 4, 8, 7},
      {"minus nine", 0xFFFFFFF7, 4, 8, 0xFFFFFFFFFFFFFFF7},
      {"a byte to a word", 0x80, 1, 4, 0xFFFFFF80},
      {"a number nothing is known of", 7, 4, 8, 7,
       ConstantAddressProvenance::Unknown},
      {"part of an address", 0x1000, 4, 8, std::nullopt,
       ConstantAddressProvenance::AddressFragment},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(C.Name);
    auto Number = NdVar::cst(C.Narrow, C.NarrowBytes);
    Number.Provenance = C.Provenance;
    checkStoredView(NdOp::INT_SEXT, Number, C.WideBytes, C.Wide);
  }
}

TEST(MedConstantPropagation, UntaggedSliceStaysVisibleToItsShift) {
  LowFunc Low;
  Low.Name = "shifted_word";
  Low.Entry = 0x1000;
  auto &Block = Low.Blocks.emplace_back();
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  Block.EndAddr = Low.Entry + 4;
  const auto Slice = NdVar::tmp(0, 1);
  const auto Result = NdVar::tmp(8, 8);
  auto &Read = Block.Ops.emplace_back();
  Read.Opcode = NdOp::SUBBYTES;
  Read.Output = Slice;
  Read.addInput(NdVar::cst(2, 4));
  Read.addInput(NdVar::cst(0, 4));
  auto &Shift = Block.Ops.emplace_back();
  Shift.Opcode = NdOp::INT_LEFT;
  Shift.Output = Result;
  Shift.addInput(NdVar::reg(mipsreg::A1, 8));
  Shift.addInput(Slice);
  auto &Write = Block.Ops.emplace_back();
  Write.Opcode = NdOp::STORE;
  Write.addInput(NdVar::reg(mipsreg::A0, 8));
  Write.addInput(Result);
  Block.Ops.emplace_back().Opcode = NdOp::RETURN;
  for (auto &Op : Block.Ops)
    Op.Addr = Low.Entry;
  const auto Med =
      LowToMedConverter().convert(Low, Arch::MIPS64, BinaryFormat::ELF);
  ASSERT_TRUE(verifyMedFunc(Med, "shifted-word"));
  const auto &Ops = Med.Blocks.front().Ops;
  const auto Use = llvm::find_if(
      Ops, [](const MedOp &Op) { return Op.Opcode == NdOp::INT_LEFT; });
  ASSERT_NE(Use, Ops.end());
  EXPECT_FALSE(Use->Inputs[1].isConst());
  EXPECT_TRUE(llvm::any_of(Ops, [&](const MedOp &Op) {
    return Op.Opcode == NdOp::SUBBYTES && Op.Output == Use->Inputs[1];
  }));
}

TEST(MedConstantPropagation, ByteProjectionSelectsOnlyOneConcatPart) {
  for (auto Architecture : {Arch::X64, Arch::AArch64, Arch::MIPS64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Args = TRI.integerArgumentLayout(BinaryFormat::ELF).Registers;
    for (unsigned Offset : {0u, 2u, 4u, 6u}) {
      for (unsigned Width : {2u, 4u}) {
        if (Offset + Width > 8)
          continue;
        for (bool Redefine : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << unsigned(Architecture) << ':' << Offset << ':'
                       << Width << ':' << Redefine);
          LowFunc Low;
          Low.Entry = 0x1000;
          Low.Name = "project_concat";
          Low.Blocks.resize(1);
          auto &Block = Low.Blocks.front();
          Block.Id = 0;
          Block.StartAddr = Low.Entry;
          Block.EndAddr = Low.Entry + 4;
          const auto Add = [&](NdOp Code, NdVar Output,
                               std::initializer_list<NdVar> Inputs) {
            LowOp Op;
            Op.Addr = Low.Entry;
            Op.Opcode = Code;
            Op.Output = Output;
            for (const auto &Input : Inputs)
              Op.addInput(Input);
            Block.Ops.push_back(Op);
          };
          const auto High = NdVar::tmp(0, 4), LowPart = NdVar::tmp(1, 4);
          const auto Joined = NdVar::tmp(2, 8), Copied = NdVar::tmp(3, 8);
          Add(NdOp::SUBBYTES, High, {NdVar::reg(Args[0], 8), NdVar::cst(0, 4)});
          Add(NdOp::SUBBYTES, LowPart,
              {NdVar::reg(Args[1], 8), NdVar::cst(0, 4)});
          Add(NdOp::CONCAT, Joined, {High, LowPart});
          Add(NdOp::COPY, Copied, {Joined});
          if (Redefine)
            Add(NdOp::CONCAT, Joined, {LowPart, High});
          const auto Projected = NdVar::tmp(4, Width);
          Add(NdOp::SUBBYTES, Projected, {Copied, NdVar::cst(Offset, 4)});
          Add(NdOp::INT_ZEXT, NdVar::reg(TRI.IntReturnReg, 8), {Projected});
          Add(NdOp::RETURN, {}, {NdVar::reg(TRI.IntReturnReg, 8)});
          const auto Med =
              LowToMedConverter().convert(Low, Architecture, BinaryFormat::ELF);
          ASSERT_TRUE(verifyMedFunc(Med, "concat-projection"));
          unsigned CrossPartReads = 0;
          for (const auto &B : Med.Blocks)
            for (const auto &Op : B.Ops) {
              if (Op.Opcode != NdOp::SUBBYTES || Op.Output.Size != Width ||
                  Op.Inputs[0].Size != 8 || !Op.Inputs[1].isConst())
                continue;
              CrossPartReads += Op.Inputs[1].ConstVal == Offset &&
                                Op.Inputs[0].Kind == MedVar::Temp;
            }
          // The 4-byte read at offset 2 straddles the boundary and must stay.
          EXPECT_EQ(CrossPartReads, Offset == 2 && Width == 4 ? 1u : 0u);
        }
      }
    }
  }
}

TEST(MedConstantPropagation, MipsUpperWordProofDoesNotFreezeRelocatableBits) {
  for (bool ProveAddress : {false, true})
    for (auto Provenance : {ConstantAddressProvenance::Scalar,
                            ConstantAddressProvenance::DataAddress,
                            ConstantAddressProvenance::AddressFragment}) {
      SCOPED_TRACE(testing::Message()
                   << ProveAddress << ':' << unsigned(Provenance));
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "lwr_upper_provenance";
      Low.Blocks.resize(1);
      auto &Block = Low.Blocks.front();
      Block.Id = 0;
      Block.StartAddr = Low.Entry;
      Block.EndAddr = Low.Entry + 4;
      auto Address = NdVar::reg(mipsreg::A0, 8);
      auto Old = NdVar::reg(mipsreg::A1, 8);
      auto Constant = NdVar::cst(ProveAddress ? 0x400003 : 0x400000, 8);
      Constant.Provenance = Provenance;
      if (ProveAddress)
        Address = Constant; // MIPS64 big-endian offset 3 is a full LWR.
      else
        Old = Constant;
      LowOp Upper;
      Upper.Addr = Low.Entry;
      Upper.Opcode = NdOp::INTRINSIC;
      Upper.Output = NdVar::tmp(0, 4);
      Upper.addInput(
          NdVar::cst(uint64_t(Intrinsic::MIPSLwrUpper), sizeof(Intrinsic)));
      Upper.addInput(Address);
      Upper.addInput(Old);
      Upper.addInput(NdVar::cst(0x12345678, 4));
      Block.Ops.push_back(Upper);
      LowOp Widen;
      Widen.Addr = Low.Entry;
      Widen.Opcode = NdOp::INT_ZEXT;
      Widen.Output = NdVar::reg(mipsreg::V0, 8);
      Widen.addInput(Upper.Output);
      Block.Ops.push_back(Widen);
      LowOp Return;
      Return.Addr = Low.Entry;
      Return.Opcode = NdOp::RETURN;
      Return.addInput(Widen.Output);
      Block.Ops.push_back(Return);
      const auto Med =
          LowToMedConverter().convert(Low, Arch::MIPS64, BinaryFormat::ELF);
      ASSERT_TRUE(verifyMedFunc(Med, "mips-upper-provenance"));
      unsigned Choices = 0;
      for (const auto &B : Med.Blocks)
        for (const auto &Op : B.Ops)
          Choices += Op.Opcode == NdOp::INTRINSIC && !Op.Dead &&
                     Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSLwrUpper);
      EXPECT_EQ(Choices,
                Provenance == ConstantAddressProvenance::Scalar ? 0u : 1u);
    }
}

} // namespace
