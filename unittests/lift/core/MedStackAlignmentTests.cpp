//===- MedStackAlignmentTests.cpp - Entry-stack alignment proofs --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check entry-stack proofs, alignment rewrites and query isolation.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/med/pass/MedEntryStackOffsets.h"
#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/X86/X64EntryFrame.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedIntegerReturnRange.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedProvenStackOffsets.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X86RegistrationDisplayJoins.h"
#include "neverd/ir/med/X86/X86ReturnSlot.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <utility>
#include <vector>

namespace {

using namespace neverd;

MedVar reg(unsigned Version, Arch Architecture = Arch::ARM) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.TheArch = Architecture;
  V.Id = 1;
  V.SSAVer = Version;
  V.Size = getTargetRegInfo(Architecture).PointerSize;
  V.RegOff = getTargetRegInfo(Architecture).StackPointer;
  return V;
}

MedVar temp(int Id, Arch Architecture = Arch::ARM) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.TheArch = Architecture;
  V.Id = Id;
  V.SSAVer = 1;
  V.Size = getTargetRegInfo(Architecture).PointerSize;
  return V;
}

MedOp op(NdOp Opcode, MedVar Output, MedVar First,
         std::optional<MedVar> Second = std::nullopt) {
  MedOp Result;
  Result.Opcode = Opcode;
  Result.Output = Output;
  Result.addInput(First);
  if (Second)
    Result.addInput(*Second);
  return Result;
}

MedFunc frameWithEntrySP(Arch Architecture = Arch::ARM) {
  MedFunc Func;
  Func.Entry = 0x1000;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.Ops.push_back(
      op(NdOp::COPY, reg(0, Architecture), reg(0, Architecture)));
  Func.Blocks.push_back(std::move(Block));
  return Func;
}

/// The value of \p Value under a form only the recursive proof follows, so a
/// query of it keeps the limits of that proof.
MedOp unmasked(MedVar Output, MedVar Value) {
  return op(
      NdOp::INT_OR, Output, Value,
      MedVar::makeConst(0, Value.Size, ConstantAddressProvenance::Scalar));
}

TEST(MedStackAlignment, SettingBitsRequiresTheArchitecturalResidue) {
  for (Arch A : {Arch::X86, Arch::ARM, Arch::X64, Arch::SPARC64}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    const auto Word = reg(0, A).Size;
    const auto Scalar = [&](uint64_t V) {
      return MedVar::makeConst(V, Word, ConstantAddressProvenance::Scalar);
    };
    auto Func = frameWithEntrySP(A);
    auto &Ops = Func.Blocks.front().Ops;
    // Start two bytes into an aligned word. On V9 %sp is 1 modulo
    // 16, so the same address ends in 1 in register-relative offsets.
    const int64_t Base = A == Arch::SPARC64 ? 2047 - 16 + 2 : -16 + 2;
    Ops.push_back(op(NdOp::INT_ADD, temp(2, A), reg(0, A), Scalar(Base)));
    Ops.push_back(op(NdOp::INT_OR, temp(3, A), temp(2, A), Scalar(3)));
    const auto Resolve = [&] {
      return entryStackOffset(Func, temp(3, A), A, BinaryFormat::ELF);
    };
    EXPECT_EQ(Resolve(), Base + 1);
    std::swap(Ops.back().Inputs[0], Ops.back().Inputs[1]);
    EXPECT_EQ(Resolve(), Base + 1);
    Ops.back().Inputs[0].Provenance = ConstantAddressProvenance::Address;
    EXPECT_FALSE(Resolve());
    Ops.back().Inputs[0] = Scalar(A == Arch::X86 ? 4 : A == Arch::ARM ? 8 : 16);
    EXPECT_FALSE(Resolve());
  }
}

TEST(MedStackAlignment, PrivateBackingRequiresTheWholeAccessAndNoObservers) {
  constexpr Arch A = Arch::SPARC64;
  auto F = frameWithEntrySP(A);
  F.FrameSize = 144;
  auto &Ops = F.Blocks.front().Ops;
  const auto At = [&](int64_t Offset) {
    return op(NdOp::INT_ADD, temp(2, A), reg(0, A),
              MedVar::makeConst(Offset, 8, ConstantAddressProvenance::Scalar));
  };
  const auto Bias = [&] { return privateFrameBias(F, A, BinaryFormat::ELF); };
  Ops.push_back(At(2047 - 144));
  Ops.push_back(op(NdOp::LOAD, temp(3, A), temp(2, A)));
  EXPECT_EQ(Bias(), 2047);
  Ops[1] = At(2047 - 145);
  EXPECT_EQ(Bias(), 0);
  Ops[1] = At(2047 - 7);
  EXPECT_EQ(Bias(), 0);
  Ops[1] = At(2047 - 8);
  EXPECT_EQ(Bias(), 2047);
  F.AnalystStackFrame = true;
  EXPECT_EQ(Bias(), 0);
  F.AnalystStackFrame = false;
  Ops.push_back(op(NdOp::CALL, {}, MedVar::makeConst(0x2000, 8)));
  EXPECT_EQ(Bias(), 0);
}

TEST(SourceStackLink, AnUnreadBackChainIsNotASecondFrame) {
  enum class Use {
    None,
    Read,
    Return,
    Escape,
    Call,
    Atomic,
    Published,
    Handler
  };
  for (Arch A : {Arch::PPC32, Arch::PPC32LE, Arch::PPC64, Arch::PPC64LE})
    for (Use Observer :
         {Use::None, Use::Read, Use::Return, Use::Escape, Use::Call,
          Use::Atomic, Use::Published, Use::Handler}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(static_cast<int>(Observer));
      const auto &TRI = getTargetRegInfo(A);
      const unsigned Bytes = TRI.PointerSize;
      const auto Constant = [&](uint64_t N) {
        return MedVar::makeConst(N, Bytes);
      };
      MedFunc F = frameWithEntrySP(A);
      F.FrameSize = 32;
      if (Observer == Use::Handler)
        F.ExceptionMetadata.emplace().Personality =
            ExceptionPersonality::Unknown;
      auto &Ops = F.Blocks.front().Ops;
      MedVar LR = reg(0, A), Result = reg(1, A);
      LR.Id = 8;
      LR.RegOff = TRI.LinkRegister;
      Result.Id = 9;
      Result.RegOff = TRI.IntReturnReg;
      Ops.push_back(op(NdOp::COPY, LR, LR));
      // stwu/stdu r1,-32(r1) followed by a private scalar access.
      const MedVar NewSP = temp(2, A);
      Ops.push_back(op(NdOp::INT_SUB, NewSP, reg(0, A), Constant(32)));
      if (Observer == Use::Published)
        Ops.push_back(op(NdOp::STORE, {}, Constant(0x4000), NewSP));
      const size_t Link = Ops.size();
      Ops.push_back(op(NdOp::STORE, {}, NewSP, reg(0, A)));
      if (Observer == Use::Atomic)
        Ops.back().MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      Ops.push_back(op(NdOp::COPY, reg(1, A), NewSP));
      Ops.push_back(op(NdOp::INT_ADD, temp(3, A), NewSP, Constant(16)));
      Ops.push_back(op(NdOp::STORE, {}, temp(3, A), Constant(45)));
      Ops.push_back(op(NdOp::LOAD,
                       Observer == Use::Escape ? temp(5, A) : Result,
                       Observer == Use::Read ? NewSP : temp(3, A)));
      if (Observer == Use::Call)
        Ops.push_back(op(NdOp::CALL, {}, Constant(0x2000)));
      if (Observer == Use::Escape)
        Ops.push_back(op(NdOp::COPY, Result, NewSP));
      Ops.push_back(op(NdOp::INT_ADD, reg(2, A), NewSP, Constant(32)));
      Ops.push_back(op(NdOp::INT_AND, temp(4, A), LR, Constant(~uint64_t{3})));
      Ops.push_back(
          op(NdOp::RETURN, {}, Observer == Use::Return ? NewSP : temp(4, A)));
      markSourceStackAccesses(F, A, BinaryFormat::ELF);
      EXPECT_EQ(Ops[Link].PrologueSave, Observer == Use::None);
      EXPECT_FALSE(Ops[Link + 3].PrologueSave);
    }
}

LowFunc boundedIntegerLeaf(Arch Architecture) {
  const auto &TRI = getTargetRegInfo(Architecture);
  LowFunc Func;
  Func.Name = "bounded_leaf";
  Func.Entry = 0x2000;
  Func.Blocks.resize(4);
  for (int I = 0; I != 4; ++I) {
    Func.Blocks[I].Id = I;
    Func.Blocks[I].StartAddr = Func.Entry + I * 16;
    Func.Blocks[I].EndAddr = Func.Entry + (I + 1) * 16;
  }
  const auto Add = [&](int Block, NdOp Opcode, NdVar Output,
                       std::initializer_list<NdVar> Inputs) {
    auto &B = Func.Blocks[Block];
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    Op.Addr = B.StartAddr;
    Op.Seq = B.Ops.size();
    for (const auto &Input : Inputs)
      Op.addInput(Input);
    B.Ops.push_back(Op);
  };
  const auto Result = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
  Add(0, NdOp::COND_BR, {},
      {NdVar::cst(0x2020, TRI.PointerSize), NdVar::reg(TRI.IntReturnReg, 1)});
  Add(1, NdOp::COPY, Result, {NdVar::cst(0, TRI.PointerSize)});
  Add(1, NdOp::BRANCH, {}, {NdVar::cst(0x2030, TRI.PointerSize)});
  Add(2, NdOp::LOAD, NdVar::tmp(1, 2), {NdVar::cst(0x4000, TRI.PointerSize)});
  Add(2, NdOp::INT_ZEXT, Result, {NdVar::tmp(1, 2)});
  Add(2, NdOp::BRANCH, {}, {NdVar::cst(0x2030, TRI.PointerSize)});
  Add(3, NdOp::RETURN, {}, {Result});
  Func.Blocks[0].Succs = {1, 2};
  Func.Blocks[1].Preds = {0};
  Func.Blocks[2].Preds = {0};
  Func.Blocks[1].Succs = {3};
  Func.Blocks[2].Succs = {3};
  Func.Blocks[3].Preds = {1, 2};
  return Func;
}

TEST(X86ReturnSlot, ARetOffTheReturnAddressByPartOfASlotJumpsToItsWord) {
  for (const Arch Architecture : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const uint16_t Slot = getTargetRegInfo(Architecture).PointerSize;
    // A push of the frame pointer, then a pop of Pop bytes before the RET.
    const auto Returning = [&](uint64_t Pop) {
      MedFunc Func = frameWithEntrySP(Architecture);
      auto &Ops = Func.Blocks[0].Ops;
      Ops.push_back(op(NdOp::INT_SUB, reg(1, Architecture),
                       reg(0, Architecture), MedVar::makeConst(Slot, Slot)));
      Ops.push_back(op(NdOp::INT_ADD, reg(2, Architecture),
                       reg(1, Architecture), MedVar::makeConst(Pop, Slot)));
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = 0x1010;
      Ops.push_back(Return);
      return Func;
    };
    int Next = 100;
    const auto NewTemp = [&] { return Next++; };
    // A 16-bit LEAVE pops two bytes: the RET takes the frame pointer's bytes
    // from the third on and the return address's first ones, and jumps there.
    MedFunc Unbalanced = Returning(2);
    ASSERT_TRUE(lowerX86ReturnTransfers(Unbalanced, Architecture,
                                        BinaryFormat::ELF, NewTemp));
    const auto &Ops = Unbalanced.Blocks[0].Ops;
    ASSERT_EQ(Ops.size(), 11u);
    const std::vector<NdOp> Opcodes = {
        NdOp::INT_SUB,   NdOp::LOAD,     NdOp::INT_ADD, NdOp::LOAD,
        NdOp::INT_RIGHT, NdOp::INT_LEFT, NdOp::INT_OR,  NdOp::INTRINSIC};
    for (size_t I = 0; I < Opcodes.size(); ++I) {
      EXPECT_EQ(Ops[3 + I].Opcode, Opcodes[I]) << I;
      EXPECT_EQ(Ops[3 + I].Addr, 0x1010u) << I;
    }
    EntryStackOffsetProof Proof(Unbalanced, Architecture, BinaryFormat::ELF);
    EXPECT_EQ(Proof.offset(Ops[3].Output), -int64_t(Slot));
    EXPECT_EQ(Proof.offset(Ops[5].Output), 0);
    EXPECT_EQ(Ops[4].Inputs[0].Id, Ops[3].Output.Id);
    EXPECT_EQ(Ops[6].Inputs[0].Id, Ops[5].Output.Id);
    EXPECT_EQ(Ops[7].Inputs[0].Id, Ops[4].Output.Id);
    EXPECT_EQ(Ops[7].Inputs[1].ConstVal, 16u);
    EXPECT_EQ(Ops[8].Inputs[0].Id, Ops[6].Output.Id);
    EXPECT_EQ(Ops[8].Inputs[1].ConstVal, (Slot - 2u) * 8u);
    // The jump: its target and the word's offset from the entry stack
    // pointer.
    ASSERT_EQ(Ops[10].NumInputs, 3u);
    EXPECT_EQ(Ops[10].Inputs[0].ConstVal,
              static_cast<uint64_t>(Intrinsic::X86ReturnTransfer));
    EXPECT_EQ(Ops[10].Inputs[1].Id, Ops[9].Output.Id);
    EXPECT_EQ(static_cast<int64_t>(Ops[10].Inputs[2].ConstVal),
              2 - int64_t(Slot));
    EXPECT_FALSE(Ops[10].Output.Size);
    // A balanced frame, and a whole slot moved as a stack probe moves its
    // return address, stay returns for the slot's own proofs.
    for (const uint64_t Pop : {uint64_t(Slot), uint64_t(0)}) {
      MedFunc Func = Returning(Pop);
      EXPECT_FALSE(lowerX86ReturnTransfers(Func, Architecture,
                                           BinaryFormat::ELF, NewTemp));
      EXPECT_EQ(Func.Blocks[0].Ops.back().Opcode, NdOp::RETURN);
    }
  }
}

TEST(X86ReturnSlot, AWholeSlotItsBlockStoredJumpsUnlessItIsTheReturnAddress) {
  for (const Arch Architecture : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const uint16_t Slot = getTargetRegInfo(Architecture).PointerSize;
    int Next = 200;
    const auto NewTemp = [&] { return Next++; };
    MedVar Incoming = temp(50, Architecture);
    Incoming.Kind = MedVar::Param;
    Incoming.SSAVer = 0;
    Incoming.RegOff = kNoParamReg;
    Incoming.Size = Slot;
    const auto Ret = [] {
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = 0x1010;
      return Return;
    };
    // The return address's own slot, overwritten with an argument: the RET
    // jumps to the argument.
    {
      MedFunc Func = frameWithEntrySP(Architecture);
      auto &Ops = Func.Blocks[0].Ops;
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(reg(0, Architecture));
      Store.addInput(Incoming);
      Ops.push_back(Store);
      Ops.push_back(Ret());
      ASSERT_TRUE(lowerX86ReturnTransfers(Func, Architecture, BinaryFormat::ELF,
                                          NewTemp));
      const MedOp &Jump = Func.Blocks[0].Ops.back();
      EXPECT_EQ(Jump.Opcode, NdOp::INTRINSIC);
      ASSERT_EQ(Jump.NumInputs, 3u);
      EXPECT_EQ(Jump.Inputs[0].ConstVal,
                static_cast<uint64_t>(Intrinsic::X86ReturnTransfer));
      EXPECT_EQ(Jump.Inputs[1].Kind, MedVar::Param);
      EXPECT_EQ(Jump.Inputs[1].Id, Incoming.Id);
      EXPECT_EQ(Jump.Inputs[2].ConstVal, 0u);
    }
    // `push reg; ret`: a slot under the return address that the block
    // stored the argument in.
    {
      MedFunc Func = frameWithEntrySP(Architecture);
      auto &Ops = Func.Blocks[0].Ops;
      Ops.push_back(op(NdOp::INT_SUB, reg(1, Architecture),
                       reg(0, Architecture), MedVar::makeConst(Slot, Slot)));
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(reg(1, Architecture));
      Store.addInput(Incoming);
      Ops.push_back(Store);
      Ops.push_back(Ret());
      ASSERT_TRUE(lowerX86ReturnTransfers(Func, Architecture, BinaryFormat::ELF,
                                          NewTemp));
      const MedOp &Jump = Func.Blocks[0].Ops.back();
      EXPECT_EQ(Jump.Opcode, NdOp::INTRINSIC);
      ASSERT_EQ(Jump.NumInputs, 3u);
      EXPECT_EQ(Jump.Inputs[1].Id, Incoming.Id);
      EXPECT_EQ(static_cast<int64_t>(Jump.Inputs[2].ConstVal), -int64_t(Slot));
    }
    // A stack probe pops its return address and pushes it back lower: the
    // slot holds the return address, and the RET returns.
    {
      MedFunc Func = frameWithEntrySP(Architecture);
      auto &Ops = Func.Blocks[0].Ops;
      const MedVar Address = temp(60, Architecture);
      Ops.push_back(op(NdOp::LOAD, Address, reg(0, Architecture)));
      Ops.push_back(op(NdOp::INT_SUB, reg(1, Architecture),
                       reg(0, Architecture),
                       MedVar::makeConst(4 * Slot, Slot)));
      MedOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(reg(1, Architecture));
      Store.addInput(Address);
      Ops.push_back(Store);
      Ops.push_back(Ret());
      EXPECT_FALSE(lowerX86ReturnTransfers(Func, Architecture,
                                           BinaryFormat::ELF, NewTemp));
      EXPECT_EQ(Func.Blocks[0].Ops.back().Opcode, NdOp::RETURN);
    }
  }
}

TEST(MedStackAlignment, M68KOnlyDischargesEvenStackAddresses) {
  constexpr Arch A = Arch::M68K;
  auto F = frameWithEntrySP(A);
  auto &Ops = F.Blocks.front().Ops;
  int Next = 2;
  const auto Check = [&](MedVar Base, int32_t Offset, uint64_t Align) {
    auto Address = temp(Next++, A);
    auto Wide = temp(Next++, A);
    Wide.Size = 8;
    Ops.push_back(op(NdOp::INT_ADD, Address, Base,
                     MedVar::makeConst(static_cast<uint32_t>(Offset), 4)));
    Ops.push_back(op(NdOp::INT_ZEXT, Wide, Address));
    auto Guard =
        op(NdOp::INTRINSIC, {},
           MedVar::makeConst(uint64_t(Intrinsic::RequireAligned), 2), Wide);
    Guard.addInput(MedVar::makeConst(Align, 8));
    Ops.push_back(Guard);
    return Wide.Id;
  };
  const auto SP = reg(0, A);
  Check(SP, 4, 2);
  const auto Odd = Check(SP, 5, 2);
  Check(SP, -6, 2);
  const auto Stronger = Check(SP, 4, 4);
  const auto Unknown = Check(temp(Next++, A), 4, 2);
  const auto Invalid = Check(SP, 4, 3);
  simplifyProvenStackAlignment(F, A, BinaryFormat::ELF);
  std::vector<int> Kept;
  for (const auto &Op : Ops)
    if (Op.Opcode == NdOp::INTRINSIC) {
      EXPECT_FALSE(Op.Dead);
      Kept.push_back(Op.Inputs[1].Id);
    }
  EXPECT_EQ(Kept, (std::vector<int>{Odd, Stronger, Unknown, Invalid}));
}

TEST(MedStackAlignment, RegistrationDisplayJoinsRequireTheWholeStackPointer) {
  const auto Entry = reg(0, Arch::X86);
  const auto Recovered = temp(2, Arch::X86);
  for (uint16_t Width : {1, 2, 4}) {
    SCOPED_TRACE(Width);
    auto Part = temp(1, Arch::X86);
    Part.Size = Width;
    MedFunc Func;
    Func.Blocks.resize(3);
    auto &Path = Func.Blocks[1];
    auto &Join = Func.Blocks[2];
    Func.Blocks[0].Id = 0;
    Path.Id = 1;
    Join.Id = 2;
    Func.Blocks[0].Succs = {1, 2};
    Path.Preds = {0, 1};
    Path.Succs = {1, 2};
    Join.Preds = {0, 1};
    const auto Initial = temp(5, Arch::X86);
    const auto Current = temp(6, Arch::X86);
    Func.Blocks[0].Ops = {op(NdOp::COPY, Initial, Entry)};
    PhiNode Loop;
    Loop.Output = Current;
    Loop.Args = {{0, Initial}, {1, Recovered}};
    Path.Phis.push_back(Loop);
    if (Width == Entry.Size) {
      Path.Ops = {op(NdOp::COPY, Recovered, Current)};
    } else {
      Path.Ops = {op(NdOp::SUBBYTES, Part, Current, MedVar::makeConst(0, 4)),
                  op(NdOp::INT_ZEXT, Recovered, Part)};
    }
    PhiNode Phi;
    Phi.Output = reg(1, Arch::X86);
    Phi.Args = {{0, Entry}, {1, Recovered}};
    Join.Phis.push_back(Phi);
    Phi.Output = reg(2, Arch::X86);
    Phi.Args[1].second = MedVar::makeUnspecified(Entry.Size, Arch::X86);
    Join.Phis.push_back(Phi);
    auto Parameter = temp(4, Arch::X86);
    Parameter.Kind = MedVar::Param;
    Parameter.SSAVer = 0;
    Parameter.RegOff = kNoParamReg;
    Phi.Output = reg(3, Arch::X86);
    Phi.Args[1].second = Parameter;
    Join.Phis.push_back(Phi);

    settleRegistrationDisplayJoins(Func);
    if (Width == Entry.Size) {
      ASSERT_EQ(Join.Phis.size(), 2u);
      EXPECT_EQ(Join.Phis.front().Output, reg(2, Arch::X86));
      ASSERT_EQ(Join.Ops.size(), 1u);
      EXPECT_EQ(Join.Ops.front().Opcode, NdOp::INT_ADD);
      EXPECT_EQ(Join.Ops.front().Inputs[1], MedVar::makeConst(0, 4));
    } else {
      EXPECT_EQ(Join.Phis.size(), 3u);
      EXPECT_TRUE(Join.Ops.empty());
    }
  }
}

struct FrameCFG {
  Arch Architecture;
  LowFunc F;
  NdVar SP;
  NdVar R;
  uint16_t Width;

  FrameCFG(Arch A, int Count) : Architecture(A) {
    const auto &TRI = getTargetRegInfo(A);
    Width = TRI.PointerSize;
    SP = NdVar::reg(TRI.StackPointer, Width);
    R = NdVar::reg(TRI.IntReturnReg, Width);
    F.Entry = 0x1000;
    F.Blocks.resize(Count);
    for (int I = 0; I < Count; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = F.Entry + 32 * I;
      F.Blocks[I].EndAddr = F.Entry + 32 * (I + 1);
    }
  }

  void add(int I, NdOp Code, NdVar Out, std::initializer_list<NdVar> In,
           bool SameInstruction = false) {
    auto &B = F.Blocks[I];
    auto &Op = B.Ops.emplace_back();
    Op.Seq = SameInstruction ? B.Ops[B.Ops.size() - 2].Seq + 1 : 0;
    Op.Addr = SameInstruction ? B.Ops[B.Ops.size() - 2].Addr
                              : B.StartAddr + B.Ops.size() - 1;
    Op.Opcode = Code;
    Op.Output = Out;
    for (const auto &V : In)
      Op.addInput(V);
  }

  void branch(int From, int To, int Other = -1) {
    const auto Target = NdVar::cst(F.Blocks[To].StartAddr, Width);
    F.Blocks[From].Succs.push_back(To);
    F.Blocks[To].Preds.push_back(From);
    if (Other < 0) {
      add(From, NdOp::BRANCH, {}, {Target});
      return;
    }
    F.Blocks[From].Succs.push_back(Other);
    F.Blocks[Other].Preds.push_back(From);
    add(From, NdOp::COND_BR, {}, {Target, NdVar::reg(R.Offset, 1)});
  }

  MedFunc convert(BinaryFormat Format = BinaryFormat::ELF) const {
    return LowToMedConverter().convert(F, Architecture, Format);
  }
};

TEST(MedStackAlignment, StackParametersFollowSignedNativeFrameAdjustments) {
  for (Arch A : {Arch::PPC32, Arch::PPC32LE, Arch::RISCV32, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(A));
    const auto Layout =
        getTargetRegInfo(A).integerArgumentLayout(BinaryFormat::ELF);
    for (bool Incoming : {false, true}) {
      SCOPED_TRACE(Incoming);
      FrameCFG G(A, 1);
      ASSERT_EQ(G.Width, 4);
      // At -O0 a negative adjustment can be encoded as a native ADD.
      // Distinguish a private word just below entry SP from the first
      // caller word, both addressed through the adjusted SP.
      const NdVar Address = NdVar::tmp(0, 4);
      G.add(0, NdOp::INT_ADD, G.SP, {G.SP, NdVar::cst(0xffffffd0, 4)});
      const int64_t At = Incoming ? Layout.EntryStackBase : -4;
      G.add(0, NdOp::INT_ADD, Address, {G.SP, NdVar::cst(48 + At, 4)});
      G.add(0, NdOp::LOAD, G.R, {Address}, true);
      G.add(0, NdOp::INT_ADD, G.SP, {G.SP, NdVar::cst(48, 4)});
      G.add(0, NdOp::RETURN, {}, {G.R});
      const auto M = G.convert();
      EXPECT_EQ(M.FrameSize, 48);
      if (!Incoming) {
        EXPECT_TRUE(M.Params.empty());
        continue;
      }
      ASSERT_EQ(M.Params.size(), Layout.Registers.size() + 1);
      for (size_t I = 0; I < Layout.Registers.size(); ++I)
        EXPECT_LT(M.Params[I].Id, 0);
      EXPECT_EQ(M.Params.back().RegOff, kNoParamReg);
      bool Read = false;
      for (const auto &Op : M.Blocks.front().Ops)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          Read |= Op.Inputs[I].Kind == MedVar::Param &&
                  Op.Inputs[I].Id == static_cast<int>(Layout.Registers.size());
      EXPECT_TRUE(Read);
    }
  }
}

/// Two exits see the same stack, not the preceding return's restored SP.
/// Exercise both direct updates and the two-op lowering of a pop.
TEST(MedStackAlignment, FrameFootprintFollowsEdgesNotExitOrder) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    FrameCFG G(A, 3);
    const auto W = G.Width;
    const auto T = NdVar::tmp(0, W);
    G.add(0, NdOp::INT_SUB, G.SP, {G.SP, NdVar::cst(64, W)});
    G.branch(0, 2, 1);
    G.add(1, NdOp::INT_ADD, G.SP, {G.SP, NdVar::cst(64, W)});
    G.add(1, NdOp::RETURN, {}, {});
    G.add(2, NdOp::INT_ADD, T, {G.SP, NdVar::cst(16, W)});
    G.add(2, NdOp::LOAD, G.R, {T}, true);
    G.add(2, NdOp::INT_ADD, T, {G.SP, NdVar::cst(64, W)});
    G.add(2, NdOp::COPY, G.SP, {T}, true);
    G.add(2, NdOp::RETURN, {}, {G.R});
    for (auto Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(static_cast<int>(Format));
      for (int Order = 0; Order < 2; ++Order) {
        const auto M = G.convert(Format);
        EXPECT_EQ(M.FrameSize, 64);
        EXPECT_EQ(M.FrameHeadroom, 0);
        EXPECT_TRUE(
            std::any_of(M.Locals.begin(), M.Locals.end(), [W](const auto &V) {
              return V.StackOff == -48 && V.Size == W;
            }));
        std::swap(G.F.Blocks[1], G.F.Blocks[2]);
      }
    }
  }
}

TEST(MedStackAlignment, FrameFootprintKeepsBothReachingOffsetsAndRealLoads) {
  FrameCFG G(Arch::X64, 4);
  G.branch(0, 2, 1);
  G.add(1, NdOp::INT_SUB, G.SP, {G.SP, NdVar::cst(64, 8)});
  G.branch(1, 3);
  G.add(2, NdOp::INT_SUB, G.SP, {G.SP, NdVar::cst(16, 8)});
  G.branch(2, 3);
  G.add(3, NdOp::INT_ADD, G.SP, {G.SP, NdVar::cst(16, 8)});
  G.add(3, NdOp::LOAD, G.R, {G.SP});
  G.add(3, NdOp::RETURN, {}, {G.R});
  for (unsigned Order = 0; Order < 2; ++Order) {
    const auto M = G.convert();
    EXPECT_EQ(M.FrameSize, 64);
    // On one path the real load starts at entry SP. Merely restoring SP
    // there, without this load, does not reserve the word.
    EXPECT_EQ(M.FrameHeadroom, 8);
    EXPECT_TRUE(std::any_of(M.Locals.begin(), M.Locals.end(),
                            [](const auto &V) { return V.StackOff == -48; }));
    std::reverse(G.F.Blocks[0].Succs.begin(), G.F.Blocks[0].Succs.end());
  }
}

TEST(MedStackAlignment, AcyclicJoinRetainsItsLastFiniteAddress) {
  // The same join is reached by increasingly long paths. This is not an
  // unbounded loop, even when the short paths arrive first.
  constexpr int Paths = limits::kStackOffsetWideningJoins + 3;
  FrameCFG G(Arch::X64, Paths + 1);
  for (int I = 0; I < Paths; ++I) {
    G.add(I, NdOp::INT_ADD, G.SP, {G.SP, NdVar::cst(8, 8)});
    G.branch(I, Paths, I + 1 == Paths ? -1 : I + 1);
  }
  G.add(Paths, NdOp::LOAD, G.R, {G.SP});
  G.add(Paths, NdOp::RETURN, {}, {G.R});
  EXPECT_EQ(G.convert().FrameHeadroom, 8 * (Paths + 1));
}

TEST(MedStackAlignment, UnknownSPIsNotTheEntryStack) {
  FrameCFG G(Arch::X64, 1);
  G.add(0, NdOp::LOAD, G.SP, {NdVar::cst(0x9000, 8)});
  G.add(0, NdOp::INT_ADD, G.R, {G.SP, NdVar::cst(128, 8)});
  G.add(0, NdOp::RETURN, {}, {G.R});
  EXPECT_EQ(G.convert().FrameHeadroom, 0);
}

TEST(MedStackAlignment, LoopCarriesAFrameAliasThroughBalancedUpdates) {
  FrameCFG G(Arch::X64, 3);
  G.add(0, NdOp::INT_SUB, G.SP, {G.SP, NdVar::cst(32, 8)});
  G.add(0, NdOp::COPY, G.R, {G.SP});
  G.branch(0, 1);
  G.add(1, NdOp::INT_SUB, G.SP, {G.SP, NdVar::cst(16, 8)});
  G.add(1, NdOp::INT_ADD, G.SP, {G.SP, NdVar::cst(16, 8)});
  G.branch(1, 1, 2);
  G.add(2, NdOp::INT_SUB, G.R, {G.R, NdVar::cst(24, 8)});
  G.add(2, NdOp::RETURN, {}, {G.R});
  const auto M = G.convert();
  EXPECT_EQ(M.FrameSize, 56);
  EXPECT_EQ(M.FrameHeadroom, 0);
}

TEST(MedIntegerReturnRange, CompleteLeafJoinsBoundEveryReturn) {
  for (Arch Architecture : {Arch::X86, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Reverse : {false, true}) {
        BinaryImage Image;
        Image.Arch = Architecture;
        Image.Format = Format;
        auto Low = boundedIntegerLeaf(Architecture);
        auto Med = LowToMedConverter().convert(Low, Architecture, Format);
        if (Reverse) {
          std::reverse(Low.Blocks.begin(), Low.Blocks.end());
          std::reverse(Med.Blocks.begin(), Med.Blocks.end());
          for (auto &Block : Med.Blocks)
            for (auto &Phi : Block.Phis)
              std::reverse(Phi.Args.begin(), Phi.Args.end());
        }
        const auto Range = integerReturnRange(Med, Low, Image);
        ASSERT_TRUE(Range) << int(Architecture) << ':' << int(Format);
        EXPECT_EQ(Range->Min, 0u);
        EXPECT_EQ(Range->Max, UINT16_MAX);
        EXPECT_EQ(Range->Size, getTargetRegInfo(Architecture).PointerSize);
      }
}

TEST(MedIntegerReturnRange, IncompleteOrUnboundedBodiesPublishNoFact) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  for (unsigned Mutation = 0; Mutation != 16; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Low = boundedIntegerLeaf(Image.Arch);
    auto Med = LowToMedConverter().convert(Low, Image.Arch, Image.Format);
    ASSERT_TRUE(integerReturnRange(Med, Low, Image));
    switch (Mutation) {
    case 0:
      Low.TruncatedPathAddresses.push_back(0x2010);
      break;
    case 1:
      Low.UnsupportedInstructionAddresses.push_back(0x2010);
      break;
    case 2:
      Low.UnsafeIndirectBranchAddresses.insert(0x2010);
      break;
    case 3:
      Low.ModuleAnalysisRoots.insert(0x2010);
      break;
    case 4:
      Low.Blocks[1].Ops[0].Opcode = NdOp::CALL;
      break;
    case 5:
      Med.SkippedSSA = true;
      break;
    case 6:
      Med.Blocks.back().Ops.back().OriginSeq = -1;
      break;
    case 7:
      Med.Blocks.back().Ops.back().Inputs[0] =
          MedVar::makeUnspecified(8, Image.Arch);
      break;
    case 8:
      Med.Blocks.back().Ops.back().Inputs[0] =
          MedVar::makeConst(0x4000, 8, ConstantAddressProvenance::Address);
      break;
    case 9:
      Med.Blocks.back().Preds.pop_back();
      break;
    case 10:
      Med.Blocks.back().Succs.push_back(999);
      break;
    case 11:
      Low.Blocks.front().Ops.resize(limits::ir::kMedIntegerReturnRangeMaxOps);
      break;
    case 12:
      ASSERT_FALSE(Med.Blocks.back().Phis.empty());
      Med.Blocks.back().Phis.front().ExceptionalEntry =
          MedVar::makeUnspecified(8, Image.Arch);
      break;
    case 13:
      ASSERT_FALSE(Med.Blocks.back().Phis.empty());
      Med.Blocks.back().Phis.front().Args.pop_back();
      break;
    case 14:
      ASSERT_FALSE(Med.Blocks.back().Phis.empty());
      Med.Blocks.front().Ops.insert(Med.Blocks.front().Ops.begin(),
                                    op(NdOp::COPY,
                                       Med.Blocks.back().Phis.front().Output,
                                       MedVar::makeConst(0, 8)));
      break;
    case 15:
      Low.Blocks[1].Ops[0].Inputs[0] =
          NdVar::reg(getTargetRegInfo(Image.Arch).StackPointer, 8);
      Med = LowToMedConverter().convert(Low, Image.Arch, Image.Format);
      break;
    }
    EXPECT_FALSE(integerReturnRange(Med, Low, Image));
  }
}

TEST(MedStackAlignment, CallResultBoundsSurviveTruncationAndSignExtension) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    auto Func = frameWithEntrySP(Architecture);
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Width = TRI.PointerSize;
    auto Result = reg(1, Architecture);
    Result.Id = 50;
    Result.RegOff = TRI.IntReturnReg;
    auto Narrow = temp(51, Architecture);
    Narrow.Size = 4;
    const auto Extended = temp(52, Architecture);
    const auto Product = temp(53, Architecture);
    const auto Rounded = temp(54, Architecture);
    const auto Aligned = temp(55, Architecture);
    const auto Allocated = reg(2, Architecture);
    auto &Ops = Func.Blocks.front().Ops;
    Ops.push_back(op(NdOp::INT_SUB, reg(1, Architecture), reg(0, Architecture),
                     MedVar::makeConst(64, Width)));
    Ops.push_back(op(NdOp::CALL, Result, MedVar::makeConst(0x2000, Width)));
    Ops.push_back(op(NdOp::SUBBYTES, Narrow, Result, MedVar::makeConst(0, 4)));
    Ops.push_back(op(NdOp::INT_SEXT, Extended, Narrow));
    Ops.push_back(
        op(NdOp::INT_MULT, Product, Extended, MedVar::makeConst(40, Width)));
    Ops.push_back(
        op(NdOp::INT_ADD, Rounded, Product, MedVar::makeConst(15, Width)));
    Ops.push_back(op(NdOp::INT_AND, Aligned, Rounded,
                     MedVar::makeConst(~uint64_t{15}, Width)));
    Ops.push_back(op(NdOp::INT_SUB, Allocated, reg(1, Architecture), Aligned));
    MedCallReturnRanges Ranges;
    for (bool Bounded : {false, true}) {
      if (Bounded)
        Ranges.try_emplace(
            0x2000, MedIntegerReturnRange{Architecture, Width, 0, 65535});
      const auto Range = entryStackOffsetRanges(
          Func, {Allocated}, Architecture, BinaryFormat::COFF,
          StackEntryKind::Call, &Ranges)[0];
      const auto Upper = entryStackOffsetUpperBounds(
          Func, {Allocated}, Architecture, BinaryFormat::COFF,
          StackEntryKind::Call, &Ranges)[0];
      ASSERT_EQ(Range.has_value(), Bounded);
      ASSERT_EQ(Upper.has_value(), Bounded);
      if (Bounded) {
        // ConstantRange may retain a conservative hull after masking. Check
        // every concrete count instead of requiring an exact lower endpoint.
        for (uint64_t Count = 0; Count <= UINT16_MAX; ++Count) {
          const int64_t Offset =
              -64 - int64_t((Count * 40 + 15) & ~uint64_t{15});
          EXPECT_LE(Range->Min, Offset);
          EXPECT_GE(Range->Max, Offset);
          EXPECT_GE(*Upper, Offset);
        }
        EXPECT_EQ(Range->Max, -64);
        EXPECT_EQ(*Upper, -64);
      }
    }
    // A signed count or a wrapping product can raise SP into the saved frame.
    Ranges.find(0x2000)->second.Max = UINT32_MAX;
    EXPECT_FALSE(entryStackOffsetUpperBounds(Func, {Allocated}, Architecture,
                                             BinaryFormat::COFF,
                                             StackEntryKind::Call, &Ranges)[0]);
    Ranges.find(0x2000)->second.Max = 65535;
    if (Width == 4) {
      Ranges.find(0x2000)->second.Max += uint64_t{1} << 32;
      EXPECT_FALSE(entryStackOffsetUpperBounds(
          Func, {Allocated}, Architecture, BinaryFormat::COFF,
          StackEntryKind::Call, &Ranges)[0]);
      Ranges.find(0x2000)->second.Max = 65535;
    }
    Ops[5].Inputs[1] = MedVar::makeConst(UINT64_MAX, Width);
    EXPECT_FALSE(entryStackOffsetUpperBounds(Func, {Allocated}, Architecture,
                                             BinaryFormat::COFF,
                                             StackEntryKind::Call, &Ranges)[0]);
  }
}

TEST(MedStackAlignment, CallBoundsDoNotHideNativeWidthOffsetWrap) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    auto Func = frameWithEntrySP(Architecture);
    const auto &TRI = getTargetRegInfo(Architecture);
    const auto Width = TRI.PointerSize;
    auto Result = reg(1, Architecture);
    Result.Id = 50;
    Result.RegOff = TRI.IntReturnReg;
    const auto Allocated = reg(2, Architecture);
    auto &Ops = Func.Blocks.front().Ops;
    Ops.push_back(op(NdOp::INT_SUB, reg(1, Architecture), reg(0, Architecture),
                     MedVar::makeConst(64, Width)));
    Ops.push_back(op(NdOp::CALL, Result, MedVar::makeConst(0x2000, Width)));
    Ops.push_back(op(NdOp::INT_SUB, Allocated, reg(1, Architecture), Result));
    const uint64_t Maximum = (uint64_t{1} << (Width * 8 - 1)) - 1;
    MedCallReturnRanges Ranges;
    Ranges.try_emplace(0x2000,
                       MedIntegerReturnRange{Architecture, Width, 0, Maximum});
    // Every count is nonnegative, but the most negative resulting offset
    // crosses the native signed boundary. An upper endpoint of -64 alone
    // would hide an address that aliases a positive entry-relative offset.
    EXPECT_FALSE(entryStackOffsetRanges(Func, {Allocated}, Architecture,
                                        BinaryFormat::COFF,
                                        StackEntryKind::Call, &Ranges)[0]);
    EXPECT_FALSE(entryStackOffsetUpperBounds(Func, {Allocated}, Architecture,
                                             BinaryFormat::COFF,
                                             StackEntryKind::Call, &Ranges)[0]);
  }
}

TEST(MedStackAlignment, DynamicResiduesDoNotInventSignedBounds) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
      const uint64_t NativeMask = Width == 4 ? UINT32_MAX : UINT64_MAX;
      auto Func = frameWithEntrySP(Architecture);
      const auto Initial = reg(1, Architecture);
      const auto Allocated = reg(2, Architecture);
      const auto Aligned = temp(20, Architecture);
      auto &Ops = Func.Blocks.front().Ops;
      Ops.push_back(op(NdOp::INT_SUB, Initial, reg(0, Architecture),
                       MedVar::makeConst(40, Width)));
      Ops.push_back(op(NdOp::INT_AND, Aligned,
                       MedVar::makeUnspecified(Width, Architecture),
                       MedVar::makeConst(NativeMask & ~uint64_t{15}, Width)));
      Ops.push_back(op(NdOp::INT_SUB, Allocated, Initial, Aligned));
      EXPECT_FALSE(entryStackOffset(Func, Allocated, Architecture, Format));
      EXPECT_FALSE(
          entryStackOffsetRanges(Func, {Allocated}, Architecture, Format)[0]);
      EXPECT_FALSE(entryStackOffsetUpperBounds(Func, {Allocated}, Architecture,
                                               Format)[0]);
      for (bool Add : {false, true}) {
        Ops.back().Opcode = Add ? NdOp::INT_ADD : NdOp::INT_SUB;
        for (uint64_t Alignment : {2u, 4u, 8u, 16u}) {
          const auto Residue = entryStackOffsetResidues(
              Func, {Allocated}, Architecture, Format, Alignment)[0];
          ASSERT_TRUE(Residue);
          // Machine-width arithmetic at both signed and unsigned boundaries
          // independently checks the same residue, including upward moves.
          const uint64_t Counts[] = {
              0, 15, 16, NativeMask >> 1, (NativeMask >> 1) + 1, NativeMask};
          for (uint64_t Count : Counts) {
            const uint64_t Amount = Count & ~uint64_t{15};
            const uint64_t Address = ((Add ? uint64_t{0} - 40 + Amount
                                           : uint64_t{0} - 40 - Amount)) &
                                     NativeMask;
            EXPECT_EQ(*Residue, Address % Alignment);
          }
        }
      }
      std::swap(Ops.back().Inputs[0], Ops.back().Inputs[1]);
      EXPECT_EQ(entryStackOffsetResidues(Func, {Allocated}, Architecture,
                                         Format, 16)[0],
                8u);
      EXPECT_FALSE(entryStackOffsetResidues(Func, {Allocated}, Architecture,
                                            Format, 32)[0]);
      for (uint64_t Alignment : {0u, 1u, 3u})
        EXPECT_FALSE(entryStackOffsetResidues(Func, {Allocated}, Architecture,
                                              Format, Alignment)[0]);
      if (Width == 4)
        EXPECT_FALSE(entryStackOffsetResidues(Func, {Allocated}, Architecture,
                                              Format, uint64_t{1} << 32)[0]);
    }
}

TEST(MedStackAlignment, ResiduesPreserveExtensionsAndRejectChangedDefinitions) {
  auto Func = frameWithEntrySP(Arch::X64);
  auto Narrow = temp(20, Arch::X64);
  Narrow.Size = 4;
  const auto Extended = temp(21, Arch::X64);
  const auto Allocated = reg(1, Arch::X64);
  auto &Ops = Func.Blocks.front().Ops;
  Ops.push_back(op(NdOp::INT_AND, Narrow, MedVar::makeUnspecified(4, Arch::X64),
                   MedVar::makeConst(UINT32_MAX - 15, 4)));
  Ops.push_back(op(NdOp::INT_SEXT, Extended, Narrow));
  Ops.push_back(op(NdOp::INT_SUB, Allocated, reg(0, Arch::X64), Extended));
  const auto Query = [&](const MedFunc &Candidate, const MedVar &Value) {
    return entryStackOffsetResidues(Candidate, {Value}, Arch::X64,
                                    BinaryFormat::COFF, 16)[0];
  };
  EXPECT_EQ(Query(Func, Allocated), 0u);
  Ops[2].Opcode = NdOp::INT_ZEXT;
  EXPECT_EQ(Query(Func, Allocated), 0u);
  for (unsigned Mode = 0; Mode != 8; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Bad = Func;
    auto &Changed = Bad.Blocks.front().Ops;
    switch (Mode) {
    case 0:
      Changed.push_back(Changed[1]);
      break;
    case 1:
      Changed[1].Dead = true;
      break;
    case 2:
      Changed[1].Inputs[0].Size = 8;
      break;
    case 3:
      Changed[1].Inputs[1].Provenance = ConstantAddressProvenance::DataAddress;
      break;
    case 4:
      Changed[2].Inputs[0].RenameTag = 1;
      break;
    case 5:
      Changed[3].Inputs[0].TheArch = Arch::AArch64;
      break;
    case 6:
      Changed[0].Inputs[0].SSAVer = 1;
      break;
    case 7:
      Changed[3].Inputs[1].Size = 4;
      break;
    }
    EXPECT_FALSE(Query(Bad, Allocated));
    EXPECT_EQ(Query(Func, Allocated), 0u);
  }
  auto Previous = Allocated;
  for (unsigned I = 0; I <= limits::ir::kMedStackAlignmentResolveDepthLimit;
       ++I) {
    const auto Next = temp(100 + I, Arch::X64);
    Ops.push_back(op(NdOp::COPY, Next, Previous));
    Previous = Next;
  }
  EXPECT_FALSE(Query(Func, Previous));
}

TEST(MedStackAlignment, ResidueJoinsNeedEverySeedAndMatchingAlternative) {
  auto Func = frameWithEntrySP(Arch::X64);
  const auto Aligned = temp(20, Arch::X64);
  const auto Allocated = reg(1, Arch::X64);
  const auto Other = temp(21, Arch::X64);
  const auto Joined = temp(22, Arch::X64);
  const auto Backedge = temp(23, Arch::X64);
  auto &Entry = Func.Blocks.front();
  Entry.Succs = {1};
  Entry.Ops.push_back(op(NdOp::INT_AND, Aligned,
                         MedVar::makeUnspecified(8, Arch::X64),
                         MedVar::makeConst(~uint64_t{15}, 8)));
  Entry.Ops.push_back(op(NdOp::INT_SUB, Allocated, reg(0, Arch::X64), Aligned));
  Entry.Ops.push_back(
      op(NdOp::INT_SUB, Other, Allocated, MedVar::makeConst(32, 8)));
  MedBlock Loop;
  Loop.Id = 1;
  Loop.StartAddr = 0x1010;
  Loop.Preds = {0, 1};
  Loop.Succs = {1};
  Loop.Phis = {{Joined, {{0, Allocated}, {1, Backedge}}},
               {Backedge, {{0, Other}, {1, Joined}}}};
  Func.Blocks.push_back(std::move(Loop));
  const auto Query = [&](const MedFunc &Candidate) {
    return entryStackOffsetResidues(Candidate, {Joined, Backedge}, Arch::X64,
                                    BinaryFormat::COFF, 16);
  };
  EXPECT_EQ(Query(Func), (std::vector<std::optional<uint64_t>>{0, 0}));
  auto Bad = Func;
  Bad.Blocks.front().Ops.back().Inputs[1] = MedVar::makeConst(24, 8);
  for (const auto &Residue : Query(Bad))
    EXPECT_FALSE(Residue);
  Bad = Func;
  Bad.Blocks.back().Phis.back().Args = {{1, Backedge}};
  for (const auto &Residue : Query(Bad))
    EXPECT_FALSE(Residue);
  Bad = Func;
  Bad.Blocks.back().Phis.back().ExceptionalEntry =
      MedVar::makeUnspecified(8, Arch::X64);
  for (const auto &Residue : Query(Bad))
    EXPECT_FALSE(Residue);
  EXPECT_EQ(Query(Func), (std::vector<std::optional<uint64_t>>{0, 0}));
}

TEST(MedStackAlignment,
     AlignedFrameWithNegativeAddStaysBelowTheSavedRegisters) {
  for (auto A : {Arch::X86, Arch::X64}) {
    auto Func = frameWithEntrySP(A);
    const unsigned Bytes = getTargetRegInfo(A).PointerSize;
    const auto Word = [Bytes](uint64_t V) {
      return MedVar::makeConst(V & (Bytes == 4 ? UINT32_MAX : UINT64_MAX),
                               Bytes);
    };
    auto &Ops = Func.Blocks.front().Ops;
    Ops.push_back(op(NdOp::INT_SUB, reg(1, A), reg(0, A), Word(48)));
    Ops.push_back(op(NdOp::INT_AND, reg(2, A), reg(1, A), Word(-64)));
    Ops.push_back(op(NdOp::INT_ADD, reg(3, A), reg(2, A), Word(-128)));
    EXPECT_FALSE(entryStackOffset(Func, reg(3, A), A, BinaryFormat::ELF));
    const auto Range = [&] {
      return entryStackOffsetRanges(Func, {reg(3, A)}, A, BinaryFormat::ELF)
          .front();
    };
    const auto Bound = Range();
    ASSERT_TRUE(Bound);
    EXPECT_EQ(Bound->Min, -48 - 63 - 128);
    EXPECT_EQ(Bound->Max, -48 - 128);
    EXPECT_EQ(
        entryStackOffsetUpperBounds(Func, {reg(3, A)}, A, BinaryFormat::ELF)
            .front(),
        -48 - 128);
    // Crossing the signed native coordinate or clearing noncontiguous
    // bits cannot establish a stack-slot exclusion.
    Ops.back().Inputs[1] = Word(uint64_t{1} << (Bytes * 8 - 1));
    EXPECT_FALSE(Range());
    Ops.back().Inputs[1] = Word(-128);
    Ops[Ops.size() - 2].Inputs[1] = Word(-65);
    EXPECT_FALSE(Range());
  }
}

TEST(MedStackAlignment, BoundedDynamicOffsetsAreNotExactOffsets) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      auto Func = frameWithEntrySP(Architecture);
      const auto Initial = reg(1, Architecture);
      const auto Allocated = reg(2, Architecture);
      const auto Amount = temp(10, Architecture);
      const auto Rounded = temp(11, Architecture);
      const auto Aligned = temp(12, Architecture);
      const auto Small = MedVar::makeUnspecified(4, Architecture);
      auto &Ops = Func.Blocks.front().Ops;
      Ops.push_back(op(NdOp::INT_SUB, Initial, reg(0, Architecture),
                       MedVar::makeConst(64, 8)));
      Ops.push_back(op(NdOp::INT_ZEXT, Amount, Small));
      Ops.push_back(
          op(NdOp::INT_ADD, Rounded, Amount, MedVar::makeConst(15, 8)));
      Ops.push_back(op(NdOp::INT_AND, Aligned, Rounded,
                       MedVar::makeConst(~uint64_t{15}, 8)));
      Ops.push_back(op(NdOp::INT_SUB, Allocated, Initial, Aligned));
      auto Bounds =
          entryStackOffsetRanges(Func, {Allocated}, Architecture, Format);
      ASSERT_TRUE(Bounds[0]);
      EXPECT_LE(Bounds[0]->Min, -64 - int64_t{0x100000000});
      EXPECT_GE(Bounds[0]->Min, -64 - int64_t{0x10000000E});
      EXPECT_EQ(Bounds[0]->Max, -64);
      EXPECT_FALSE(entryStackOffset(Func, Allocated, Architecture, Format));
      // An unconstrained 64-bit amount can wrap to either side of the frame.
      Ops[2] = op(NdOp::COPY, Amount, MedVar::makeUnspecified(8, Architecture));
      EXPECT_FALSE(
          entryStackOffsetRanges(Func, {Allocated}, Architecture, Format)[0]);
    }
}

TEST(MedStackAlignment, N32StackAddressesUseTheCompleteMachineRegister) {
  for (Arch Architecture : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    auto Func = frameWithEntrySP(Architecture);
    auto &Ops = Func.Blocks.front().Ops;
    auto Entry = reg(0, Architecture);
    auto Frame = reg(1, Architecture);
    Entry.Size = Frame.Size = 8;
    Ops.front() = op(NdOp::COPY, Entry, Entry);
    Ops.push_back(op(NdOp::INT_SUB, Frame, Entry, MedVar::makeConst(96, 8)));
    EXPECT_EQ(entryStackOffset(Func, Frame, Architecture, BinaryFormat::ELF),
              -96);
    auto Word = temp(40, Architecture);
    auto Adjusted = temp(41, Architecture);
    Ops.push_back(op(NdOp::SUBBYTES, Word, Frame, MedVar::makeConst(0, 4)));
    Ops.push_back(op(NdOp::INT_ADD, Adjusted, Word, MedVar::makeConst(32, 4)));
    auto Restored = reg(2, Architecture);
    Restored.Size = 8;
    Ops.push_back(op(NdOp::INT_SEXT, Restored, Adjusted));
    EXPECT_EQ(entryStackOffset(Func, Restored, Architecture, BinaryFormat::ELF),
              -64);
    Ops.back().Opcode = NdOp::INT_ZEXT;
    EXPECT_FALSE(
        entryStackOffset(Func, Restored, Architecture, BinaryFormat::ELF));
    Ops.back().Opcode = NdOp::INT_SEXT;
    Ops[2].Inputs[1] = MedVar::makeConst(4, 4);
    EXPECT_FALSE(
        entryStackOffset(Func, Restored, Architecture, BinaryFormat::ELF));
    Frame.Size = 4;
    EXPECT_FALSE(
        entryStackOffset(Func, Frame, Architecture, BinaryFormat::ELF));
  }
}

TEST(MedStackAlignment, LinearChainsKeepTheirOffsetPastTheDepthLimit) {
  // A long run of pushes and pops is one chain of displacements, not nested
  // proofs, so its offset is proved however long the run is.
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
      auto Func = frameWithEntrySP(Architecture);
      auto &Ops = Func.Blocks.front().Ops;
      const unsigned Pushes =
          3 * unsigned(limits::ir::kMedStackAlignmentResolveDepthLimit);
      MedVar Previous = reg(0, Architecture);
      MedVar Deepest;
      for (unsigned I = 0; I != 2 * Pushes; ++I) {
        const MedVar Next = temp(100 + I, Architecture);
        if (I == Pushes) {
          Ops.push_back(op(NdOp::COPY, Next, Previous));
          Deepest = Next;
        } else
          Ops.push_back(op(I < Pushes ? NdOp::INT_SUB : NdOp::INT_ADD, Next,
                           Previous, MedVar::makeConst(8, Width)));
        Previous = Next;
      }
      const int64_t Bottom = -8 * int64_t(Pushes);
      EXPECT_EQ(entryStackOffset(Func, Deepest, Architecture, Format), Bottom);
      // Pushes-1 pops follow the copy.
      EXPECT_EQ(entryStackOffset(Func, Previous, Architecture, Format), -8);
      EXPECT_EQ(
          entryStackOffsets(Func, {Previous, Deepest}, Architecture, Format),
          (std::vector<std::optional<int64_t>>{-8, Bottom}));
    }
}

TEST(MedStackAlignment, SubtractNegativeCleansUpALoopedOutgoingFrame) {
  for (const auto A : {Arch::X86, Arch::X64}) {
    auto F = frameWithEntrySP(A);
    const unsigned Width = getTargetRegInfo(A).PointerSize;
    auto Constant = [&](int64_t V) {
      return MedVar::makeConst(Width == 4 ? uint32_t(V) : uint64_t(V), Width,
                               ConstantAddressProvenance::Scalar);
    };
    F.Blocks[0].Ops.push_back(
        op(NdOp::INT_SUB, reg(1, A), reg(0, A), Constant(48)));
    F.Blocks[0].Succs = {1};
    MedBlock Header;
    Header.Id = 1;
    Header.Preds = {0, 1};
    Header.Succs = {1};
    PhiNode Join;
    Join.Output = reg(2, A);
    Join.Args = {{0, reg(1, A)}, {1, reg(4, A)}};
    Header.Phis.push_back(Join);
    Header.Ops.push_back(
        op(NdOp::INT_SUB, reg(3, A), reg(2, A), Constant(128)));
    Header.Ops.push_back(
        op(NdOp::INT_SUB, reg(4, A), reg(3, A), Constant(-128)));
    F.Blocks.push_back(std::move(Header));
    const auto Bound = [&] {
      return entryStackOffsetUpperBounds(F, {reg(3, A)}, A, BinaryFormat::ELF)
          .front();
    };
    EXPECT_EQ(Bound(), -176);
    F.Blocks.back().Ops.back().Inputs[1] = Constant(-129);
    EXPECT_FALSE(Bound());
    F.Blocks.back().Ops.back().Inputs[1] =
        Constant(Width == 4 ? INT32_MIN : INT64_MIN);
    EXPECT_FALSE(Bound());
  }
}

TEST(MedStackAlignment, NegativeFrameAddSeedsAStackJoinButNotAWrappingCycle) {
  const Arch A = Arch::X86;
  auto F = frameWithEntrySP(A);
  const MedVar Frame = temp(1, A), Head = temp(2, A), Back = temp(3, A);
  F.Blocks[0].Ops.push_back(op(NdOp::INT_ADD, Frame, reg(0, A),
                               MedVar::makeConst(uint64_t(-128), 4)));
  MedBlock Loop;
  Loop.Id = 1;
  Loop.Preds = {0, 1};
  Loop.Succs = {1};
  PhiNode Join;
  Join.Output = Head;
  Join.Args = {{0, Frame}, {1, Back}};
  Loop.Phis.push_back(Join);
  Loop.Ops.push_back(op(NdOp::INT_SUB, Back, Head, MedVar::makeConst(4, 4)));
  F.Blocks[0].Succs = {1};
  F.Blocks.push_back(std::move(Loop));
  const auto Bound = [&] {
    return entryStackOffsetUpperBounds(F, {Head}, A, BinaryFormat::ELF).front();
  };
  EXPECT_EQ(Bound(), -128);
  F.Blocks[1].Ops.front().Opcode = NdOp::INT_ADD;
  EXPECT_FALSE(Bound());
  F.Blocks[1].Ops.front().Opcode = NdOp::INT_SUB;
  F.Blocks[0].Ops.back().Inputs[1] = MedVar::makeUnspecified(4, A);
  EXPECT_FALSE(Bound());
}

TEST(MedStackAlignment, UpperBoundsHoldBelowLoopedDynamicAllocations) {
  // A loop that allocates an unsigned amount on each turn lowers the stack
  // pointer without a lower bound; it still never rises above the frame.
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Raises : {false, true}) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(Raises);
        auto Func = frameWithEntrySP(Architecture);
        const MedVar Frame = temp(1, Architecture);
        const MedVar Head = temp(2, Architecture);
        const MedVar Lowered = temp(3, Architecture);
        const MedVar Amount = temp(4, Architecture);
        Func.Blocks[0].Ops.push_back(op(NdOp::INT_SUB, Frame,
                                        reg(0, Architecture),
                                        MedVar::makeConst(64, 8)));
        MedBlock Loop;
        Loop.Id = 1;
        Loop.StartAddr = 0x1010;
        PhiNode Join;
        Join.Output = Head;
        Join.Args = {{0, Frame}, {1, Lowered}};
        Loop.Phis.push_back(Join);
        Loop.Ops.push_back(op(NdOp::INT_ZEXT, Amount,
                              MedVar::makeUnspecified(4, Architecture)));
        // A raise on every turn has no bound at all.
        Loop.Ops.push_back(
            Raises ? op(NdOp::INT_ADD, Lowered, Head, MedVar::makeConst(8, 8))
                   : op(NdOp::INT_SUB, Lowered, Head, Amount));
        Func.Blocks.push_back(std::move(Loop));
        EXPECT_FALSE(entryStackOffset(Func, Lowered, Architecture, Format));
        const auto Bounds = entryStackOffsetUpperBounds(
            Func, {Head, Lowered, Frame}, Architecture, Format);
        ASSERT_EQ(Bounds.size(), 3u);
        if (Raises) {
          EXPECT_FALSE(Bounds[0]);
          EXPECT_FALSE(Bounds[1]);
        } else {
          EXPECT_EQ(Bounds[0], -64);
          EXPECT_EQ(Bounds[1], -64);
        }
        EXPECT_EQ(Bounds[2], -64);
      }
}

TEST(MedStackAlignment, AGuardedCounterBoundsRepeatedStackAllocations) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    const auto Width = getTargetRegInfo(Architecture).PointerSize;
    for (unsigned Mutation = 0; Mutation != 18; ++Mutation) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(Mutation);
      auto Func = frameWithEntrySP(Architecture);
      Func.Blocks.resize(6);
      for (int I = 0; I != 6; ++I) {
        Func.Blocks[I].Id = I;
        Func.Blocks[I].StartAddr = 0x1000 + I * 0x10;
      }
      auto &Entry = Func.Blocks[0];
      auto &Header = Func.Blocks[1];
      auto &Update = Func.Blocks[2];
      auto &Middle = Func.Blocks[3];
      auto &Latch = Func.Blocks[4];
      auto &Exit = Func.Blocks[5];
      Entry.Succs = {1};
      Header.Preds = {0, 4};
      Header.Succs = {2, 5};
      Update.Preds = {1};
      Update.Succs = {3};
      Middle.Preds = {2};
      Middle.Succs = {4};
      Latch.Preds = {3};
      Latch.Succs = {1};
      Exit.Preds = {1};
      Entry.Ops.push_back(op(NdOp::INT_SUB, reg(1, Architecture),
                             reg(0, Architecture),
                             MedVar::makeConst(32, Width)));
      auto Count = temp(10, Architecture);
      Count.Size = 1;
      auto Next = temp(11, Architecture);
      Next.Size = 1;
      auto Condition = temp(12, Architecture);
      Condition.Size = 1;
      Header.Phis = {{reg(2, Architecture),
                      {{0, reg(1, Architecture)}, {4, reg(3, Architecture)}}},
                     {Count, {{0, MedVar::makeConst(0, 1)}, {4, Next}}}};
      Header.Ops = {
          op(NdOp::INT_LESSEQUAL, Condition, MedVar::makeConst(16, 1), Count),
          op(NdOp::COND_BR, {}, MedVar::makeConst(Exit.StartAddr, Width),
             Condition)};
      Update.Ops = {op(NdOp::INT_SUB, reg(3, Architecture),
                       reg(2, Architecture), MedVar::makeConst(16, Width)),
                    op(NdOp::INT_ADD, Next, Count, MedVar::makeConst(4, 1))};
      switch (Mutation) {
      case 0:
        break;
      case 1: // The counter can wrap back under the limit.
        Header.Ops[0].Inputs[0] = MedVar::makeConst(254, 1);
        break;
      case 2: // The guard's wrong edge enters the loop.
        Header.Ops[1].Inputs[0].ConstVal = Update.StartAddr;
        break;
      case 3: // An ordinary bypass can miss both updates.
        Header.Succs.push_back(4);
        Latch.Preds.push_back(1);
        break;
      case 4: // Another entry does not establish this invocation's counter.
        Update.Preds.push_back(0);
        Entry.Succs.push_back(2);
        break;
      case 5: // The allocation may repeat within one counter iteration.
        Middle.Succs.push_back(2);
        Update.Preds.push_back(3);
        break;
      case 6:
        Header.Phis[1].Args[0].second =
            MedVar::makeUnspecified(1, Architecture);
        break;
      case 7:
        Update.Ops[1].Inputs[1] = MedVar::makeConst(0, 1);
        break;
      case 8:
        Header.Ops[0].Opcode = NdOp::INT_SLESSEQUAL;
        break;
      case 9:
        Header.Phis[0].ExceptionalEntry =
            MedVar::makeUnspecified(Width, Architecture);
        break;
      case 10:
        Header.Phis[1].Args[1].first = 3;
        break;
      case 11:
        Update.Ops[0].Inputs[1].Provenance =
            ConstantAddressProvenance::DataAddress;
        break;
      case 12:
        Header.Ops[0].Inputs[1].Size = 2;
        break;
      case 13:
        Func.ModuleAnalysisRoots.insert(Update.StartAddr);
        break;
      case 14:
        Update.Ops[1].MemoryOrdering = NdMemoryOrdering::Relaxed;
        break;
      case 15:
        Update.Ops[0].Inputs[1].ConstVal = UINT64_C(1) << (Width * 8 - 1);
        break;
      case 16:
        Header.Ops[0].Inputs[0].Provenance =
            ConstantAddressProvenance::DataAddress;
        break;
      case 17:
        Func.ModuleAnalysisRoots.insert(Header.StartAddr);
        break;
      }
      const auto Bounds = entryStackOffsetRanges(
          Func, {reg(2, Architecture)}, Architecture, BinaryFormat::COFF);
      EXPECT_FALSE(entryStackOffset(Func, reg(2, Architecture), Architecture,
                                    BinaryFormat::COFF));
      if (Mutation) {
        EXPECT_FALSE(Bounds[0]);
        continue;
      }
      ASSERT_TRUE(Bounds[0]);
      EXPECT_EQ(Bounds[0]->Min, -96);
      EXPECT_EQ(Bounds[0]->Max, -32);
      // Independently enumerate the original unsigned loop, including the
      // final header visit that fails the guard.
      int64_t Stack = -32;
      for (unsigned Counter = 0;; Counter += 4) {
        EXPECT_LE(Bounds[0]->Min, Stack);
        EXPECT_GE(Bounds[0]->Max, Stack);
        if (Counter >= 16)
          break;
        Stack -= 16;
      }
      // The other branch polarity and the low-byte / extension sequence
      // represent the same finite loop. Subtracting a negative immediate
      // still increments at the counter's machine width.
      Header.Ops[0] =
          op(NdOp::INT_LESS, Condition, Count, MedVar::makeConst(16, 1));
      Header.Ops[1].Inputs[0].ConstVal = Update.StartAddr;
      Update.Ops[1].Opcode = NdOp::INT_SUB;
      Update.Ops[1].Inputs[1].ConstVal = uint64_t{0} - 4;
      auto Wide = temp(20, Architecture);
      auto Narrow = temp(21, Architecture);
      Narrow.Size = 1;
      Update.Ops.push_back(op(NdOp::INT_ZEXT, Wide, Next));
      Update.Ops.push_back(
          op(NdOp::SUBBYTES, Narrow, Wide, MedVar::makeConst(0, 4)));
      Header.Phis[1].Args[1].second = Narrow;
      const auto Copied = entryStackOffsetRanges(
          Func, {reg(2, Architecture)}, Architecture, BinaryFormat::COFF);
      ASSERT_TRUE(Copied[0]);
      EXPECT_EQ(Copied[0]->Min, Bounds[0]->Min);
      EXPECT_EQ(Copied[0]->Max, Bounds[0]->Max);
    }
  }
}

TEST(MedStackAlignment, ExceptionalStackRangesAreQueryLocalAndKeepAllEntries) {
  auto Func = frameWithEntrySP(Arch::X64);
  auto &EntryOps = Func.Blocks[0].Ops;
  EntryOps.push_back(op(NdOp::INT_SUB, reg(1, Arch::X64), reg(0, Arch::X64),
                        MedVar::makeConst(72, 8)));
  MedBlock Handler;
  Handler.Id = 1;
  Handler.StartAddr = 0x1020;
  PhiNode Join;
  Join.Output = reg(2, Arch::X64);
  Join.Args = {{0, reg(1, Arch::X64)}};
  Join.ExceptionalEntry = MedVar::makeUnspecified(8, Arch::X64);
  Handler.Phis.push_back(Join);
  Handler.Ops.push_back(op(NdOp::INT_SUB, reg(3, Arch::X64), Join.Output,
                           MedVar::makeConst(8, 8)));
  Func.Blocks.push_back(std::move(Handler));
  const auto Value = reg(3, Arch::X64);
  EXPECT_FALSE(entryStackOffset(Func, Value, Arch::X64, BinaryFormat::COFF));
  EXPECT_FALSE(
      entryStackOffsetRanges(Func, {Value}, Arch::X64, BinaryFormat::COFF)[0]);
  const auto Query = [&](const ProvenStackOffsetRange &Seed) {
    return entryStackOffsetRangesFromProvenDefinitions(
        Func, {Value}, {Seed}, Arch::X64, BinaryFormat::COFF,
        StackEntryKind::Call)[0];
  };
  const ProvenStackOffsetRange Seed{
      nullptr, &Func.Blocks[1].Phis[0], {-104, -72}};
  const auto Range = Query(Seed);
  ASSERT_TRUE(Range);
  EXPECT_EQ(Range->Min, -112);
  EXPECT_EQ(Range->Max, -80);
  EXPECT_FALSE(entryStackOffset(Func, Value, Arch::X64, BinaryFormat::COFF));
  // A copy of a definition is not the current occurrence in this function.
  const auto Detached = Func.Blocks[1].Phis[0];
  EXPECT_FALSE(Query({nullptr, &Detached, {-104, -72}}));
  EXPECT_FALSE(Query({nullptr, &Func.Blocks[1].Phis[0], {-72, -104}}));
  const auto Conflicting = entryStackOffsetRangesFromProvenDefinitions(
      Func, {Value}, {Seed, {nullptr, &Func.Blocks[1].Phis[0], {-64, -32}}},
      Arch::X64, BinaryFormat::COFF, StackEntryKind::Call);
  EXPECT_FALSE(Conflicting[0]);
}

TEST(MedStackAlignment, ScaledDynamicAllocationsRetainMachineWidthBounds) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    const auto Width = getTargetRegInfo(Architecture).PointerSize;
    for (uint64_t Factor : {uint64_t{3}, uint64_t{48}}) {
      auto Func = frameWithEntrySP(Architecture);
      const auto Amount = temp(10, Architecture);
      const auto Scaled = temp(11, Architecture);
      const auto Allocated = reg(1, Architecture);
      auto &Ops = Func.Blocks.front().Ops;
      Ops.push_back(
          op(NdOp::INT_ZEXT, Amount, MedVar::makeUnspecified(1, Architecture)));
      Ops.push_back(
          op(NdOp::INT_MULT, Scaled, Amount, MedVar::makeConst(Factor, Width)));
      Ops.push_back(op(NdOp::INT_SUB, Allocated, reg(0, Architecture), Scaled));
      const auto Bounds = entryStackOffsetRanges(
          Func, {Allocated}, Architecture, BinaryFormat::ELF);
      ASSERT_TRUE(Bounds[0]);
      // Compare against every possible input byte, independently of the
      // interval arithmetic used by the proof.
      for (int64_t Count = 0; Count <= UINT8_MAX; ++Count) {
        const int64_t Offset = -Count * static_cast<int64_t>(Factor);
        EXPECT_LE(Bounds[0]->Min, Offset);
        EXPECT_GE(Bounds[0]->Max, Offset);
      }
      EXPECT_LE(Bounds[0]->Max, 0);
      EXPECT_FALSE(
          entryStackOffset(Func, Allocated, Architecture, BinaryFormat::ELF));
      // Multiplication is modular, not an unbounded signed product: an
      // unconstrained input may wrap to either side of the entry frame.
      Ops[1] =
          op(NdOp::COPY, Amount, MedVar::makeUnspecified(Width, Architecture));
      EXPECT_FALSE(entryStackOffsetRanges(Func, {Allocated}, Architecture,
                                          BinaryFormat::ELF)[0]);
    }
  }
}

TEST(MedStackAlignment, FixedChoicesRequireAnOriginOnEveryPath) {
  for (Arch A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    const auto SP = reg(0, A);
    const auto First = temp(1, A);
    const auto Last = temp(2, A);
    const auto Amount = temp(3, A);
    const auto Dynamic = temp(4, A);
    const auto Copy = temp(5, A);
    const auto Join = temp(6, A);
    auto F = frameWithEntrySP(A);
    auto &Entry = F.Blocks.front();
    Entry.Succs = {1};
    Entry.Ops.push_back(
        op(NdOp::INT_ADD, First, SP, MedVar::makeConst(4, SP.Size)));
    Entry.Ops.push_back(
        op(NdOp::INT_ADD, Last, SP, MedVar::makeConst(16, SP.Size)));
    Entry.Ops.push_back(
        op(NdOp::INT_ZEXT, Amount, MedVar::makeUnspecified(1, A)));
    Entry.Ops.push_back(op(NdOp::INT_ADD, Dynamic, First, Amount));
    MedBlock Loop;
    Loop.Id = 1;
    Loop.StartAddr = 0x1010;
    Loop.Succs = {1};
    Loop.Preds = {0, 1};
    Loop.Phis = {{Join, {{0, First}, {1, Copy}}}};
    Loop.Ops.push_back(op(NdOp::COPY, Copy, Last));
    F.Blocks.push_back(std::move(Loop));
    {
      EntryStackOffsetProof Proof(F, A, BinaryFormat::ELF);
      EXPECT_FALSE(Proof.offset(Join));
      const auto Choices = Proof.fixedAlternatives(Join);
      ASSERT_TRUE(Choices);
      EXPECT_EQ(Choices->Offsets, (std::vector<int64_t>{4, 16}));
      ASSERT_EQ(Choices->Joins.size(), 1u);
      EXPECT_EQ(Choices->Joins.front(), &F.Blocks[1].Phis.front());
      EXPECT_FALSE(Proof.offset(Join));
    }
    // An interval is not evidence of reading every argument in it.
    F.Blocks[1].Ops.front().Inputs[0] = Dynamic;
    ASSERT_TRUE(
        entryStackOffsetRanges(F, {Join}, A, BinaryFormat::ELF).front());
    EXPECT_FALSE(
        EntryStackOffsetProof(F, A, BinaryFormat::ELF).fixedAlternatives(Join));
    // A detached copy cycle still lacks its own entry origin.
    F.Blocks[1].Ops.front().Inputs[0] = Copy;
    EXPECT_FALSE(
        EntryStackOffsetProof(F, A, BinaryFormat::ELF).fixedAlternatives(Join));
  }
}

TEST(MedStackAlignment, EveryPhiComponentNeedsItsOwnOutsideOrigin) {
  for (bool Dynamic : {false, true})
    for (bool Unseeded : {false, true}) {
      auto Func = frameWithEntrySP(Arch::X64);
      const auto Initial = reg(1, Arch::X64);
      const auto A = reg(2, Arch::X64);
      const auto B = reg(3, Arch::X64);
      const auto C = reg(4, Arch::X64);
      auto &Ops = Func.Blocks.front().Ops;
      const auto Amount = temp(20, Arch::X64);
      Ops.push_back(
          op(NdOp::INT_ZEXT, Amount, MedVar::makeUnspecified(1, Arch::X64)));
      Ops.push_back(op(NdOp::INT_SUB, Initial, reg(0, Arch::X64),
                       Dynamic ? Amount : MedVar::makeConst(64, 8)));
      MedBlock Loop;
      Loop.Id = 1;
      Loop.Phis = {{A, {{0, Initial}, {1, B}}},
                   {B, {{1, C}}},
                   {C, {{1, Unseeded ? B : A}}}};
      Func.Blocks.push_back(std::move(Loop));
      const auto Bounds =
          entryStackOffsetRanges(Func, {A, B, C}, Arch::X64, BinaryFormat::ELF);
      for (const auto &Range : Bounds) {
        EXPECT_EQ(Range.has_value(), !Unseeded);
        if (Range) {
          EXPECT_EQ(Range->Min, Dynamic ? -255 : -64);
          EXPECT_EQ(Range->Max, Dynamic ? 0 : -64);
        }
      }
      if (Unseeded)
        EXPECT_FALSE(entryStackOffset(Func, A, Arch::X64, BinaryFormat::ELF));
    }
}

TEST(MedStackAlignment, CopiesPreserveLoopStackOriginsAndRanges) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM})
    for (bool Dynamic : {false, true})
      for (bool Unseeded : {false, true}) {
        SCOPED_TRACE(static_cast<unsigned>(Architecture));
        SCOPED_TRACE(Dynamic);
        SCOPED_TRACE(Unseeded);
        auto Func = frameWithEntrySP(Architecture);
        const auto Width = getTargetRegInfo(Architecture).PointerSize;
        const auto Initial = reg(1, Architecture);
        const auto LoopValue = reg(2, Architecture);
        const auto Copy = reg(3, Architecture);
        const auto Exit = reg(4, Architecture);
        const auto Amount = temp(10, Architecture);
        auto &Ops = Func.Blocks.front().Ops;
        Ops.push_back(op(NdOp::INT_ZEXT, Amount,
                         MedVar::makeUnspecified(1, Architecture)));
        Ops.push_back(op(NdOp::INT_SUB, Initial, reg(0, Architecture),
                         Dynamic ? Amount : MedVar::makeConst(64, Width)));
        MedBlock Loop;
        Loop.Id = 1;
        Loop.Phis = {{LoopValue, {{0, Unseeded ? Copy : Initial}, {1, Copy}}},
                     {Exit, {{0, Initial}, {1, Copy}}}};
        Loop.Ops.push_back(op(NdOp::COPY, Copy, LoopValue));
        Func.Blocks.push_back(std::move(Loop));
        const auto Bounds = entryStackOffsetRanges(
            Func, {Exit, Copy, LoopValue}, Architecture, BinaryFormat::ELF);
        for (const auto &Range : Bounds) {
          EXPECT_EQ(Range.has_value(), !Unseeded);
          if (Range) {
            EXPECT_EQ(Range->Min, Dynamic ? -255 : -64);
            EXPECT_EQ(Range->Max, Dynamic ? 0 : -64);
          }
        }
        EXPECT_EQ(entryStackOffset(Func, Exit, Architecture, BinaryFormat::ELF),
                  !Dynamic && !Unseeded ? std::optional<int64_t>(-64)
                                        : std::nullopt);
        // A changing backedge cannot inherit the invariant of a copy cycle.
        Func.Blocks.back().Ops.back() =
            op(NdOp::INT_SUB, Copy, LoopValue, MedVar::makeConst(1, Width));
        EXPECT_FALSE(entryStackOffsetRanges(Func, {Exit}, Architecture,
                                            BinaryFormat::ELF)[0]);
      }
}

TEST(MedStackAlignment, ProvenDefinitionsComposeOnlyWithinTheirQuery) {
  auto Func = frameWithEntrySP(Arch::X86);
  const auto Loaded = temp(2, Arch::X86);
  const auto Restored = reg(1, Arch::X86);
  const auto Adjusted = reg(2, Arch::X86);
  auto &Ops = Func.Blocks[0].Ops;
  Ops.push_back(op(NdOp::LOAD, Loaded, reg(0, Arch::X86)));
  Ops.push_back(op(NdOp::COPY, Restored, Loaded));
  Ops.push_back(
      op(NdOp::INT_ADD, Adjusted, Restored, MedVar::makeConst(16, 4)));
  const ProvenStackOffset Seed{&Ops[1], -64};
  EXPECT_EQ(entryStackOffsetsFromProvenDefinitions(
                Func, {Adjusted}, {Seed}, Arch::X86, BinaryFormat::COFF,
                StackEntryKind::Call)[0],
            -48);
  EXPECT_FALSE(entryStackOffset(Func, Adjusted, Arch::X86, BinaryFormat::COFF));
  EXPECT_EQ(Ops[1].Opcode, NdOp::LOAD);
  EXPECT_FALSE(entryStackOffsetsFromProvenDefinitions(
      Func, {Adjusted}, {Seed, {&Ops[1], -32}}, Arch::X86, BinaryFormat::COFF,
      StackEntryKind::Call)[0]);
  auto Foreign = Ops[1];
  EXPECT_FALSE(entryStackOffsetsFromProvenDefinitions(
      Func, {Adjusted}, {{&Foreign, -64}}, Arch::X86, BinaryFormat::COFF,
      StackEntryKind::Call)[0]);
  auto Narrow = Adjusted;
  Narrow.Size = 2;
  EXPECT_FALSE(entryStackOffsetsFromProvenDefinitions(
      Func, {Narrow}, {Seed}, Arch::X86, BinaryFormat::COFF,
      StackEntryKind::Call)[0]);
}

TEST(MedStackAlignment, RelativeQueriesNeverInheritTheParentStackOrigin) {
  auto Func = frameWithEntrySP(Arch::X86);
  const auto Private = reg(1, Arch::X86);
  const auto Pushed = reg(2, Arch::X86);
  auto &Ops = Func.Blocks[0].Ops;
  Ops.push_back(op(NdOp::COPY, Private, reg(0, Arch::X86)));
  Ops.push_back(op(NdOp::INT_SUB, Pushed, Private, MedVar::makeConst(8, 4)));
  auto Check = [&](llvm::ArrayRef<MedVar> Values) {
    return stackOffsetsRelativeToDefinition(Func, Values, Ops[1], Arch::X86,
                                            BinaryFormat::COFF);
  };
  EXPECT_EQ(Check({Pushed})[0], -8);
  EXPECT_FALSE(Check({reg(0, Arch::X86)})[0]);
  PhiNode Phi;
  Phi.Output = reg(3, Arch::X86);
  Phi.Args = {{0, Pushed}, {1, Pushed}};
  Func.Blocks[0].Phis.push_back(Phi);
  EXPECT_EQ(Check({Phi.Output})[0], -8);
  Func.Blocks[0].Phis[0].Args[1].second = reg(0, Arch::X86);
  EXPECT_FALSE(Check({Phi.Output})[0]);
  Func.Blocks[0].Phis[0].Args[1].second = Pushed;
  Func.Blocks[0].Phis[0].ExceptionalEntry = reg(0, Arch::X86);
  EXPECT_FALSE(Check({Phi.Output})[0]);
}

TEST(MedStackAlignment,
     Native32BitMemoryAddressContainersKeepTheirFrameOrigin) {
  for (Arch Architecture : {Arch::X86, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      auto Func = frameWithEntrySP(Architecture);
      auto &Ops = Func.Blocks[0].Ops;
      const auto Address = temp(2, Architecture);
      auto Wide = temp(3, Architecture);
      Wide.Size = 8;
      Ops.push_back(op(NdOp::INT_SUB, Address, reg(0, Architecture),
                       MedVar::makeConst(20, 4)));
      Ops.push_back(op(NdOp::INT_ZEXT, Wide, Address));
      EXPECT_EQ(entryStackOffset(Func, Wide, Architecture, Format), -20);
      Ops.back().Opcode = NdOp::INT_SEXT;
      EXPECT_FALSE(entryStackOffset(Func, Wide, Architecture, Format));
      Ops.back().Opcode = NdOp::COPY;
      EXPECT_FALSE(entryStackOffset(Func, Wide, Architecture, Format));
      Ops.back().Opcode = NdOp::INT_ZEXT;
      Ops.push_back(Ops.back());
      EXPECT_FALSE(entryStackOffset(Func, Wide, Architecture, Format));
    }
}

TEST(MedStackAlignment, WiderSeedsAndTruncatedPointersAreNotNativeAddresses) {
  auto Func = frameWithEntrySP(Arch::X86);
  auto Wide = reg(0, Arch::X86);
  Wide.Size = 8;
  Func.Blocks[0].Ops = {op(NdOp::COPY, Wide, Wide)};
  EXPECT_FALSE(entryStackOffset(Func, Wide, Arch::X86, BinaryFormat::ELF));
  Func = frameWithEntrySP(Arch::X64);
  auto Narrow = temp(2, Arch::X64);
  Narrow.Size = 4;
  Wide = temp(3, Arch::X64);
  Func.Blocks[0].Ops.push_back(
      op(NdOp::SUBBYTES, Narrow, reg(0, Arch::X64), MedVar::makeConst(0, 4)));
  Func.Blocks[0].Ops.push_back(op(NdOp::INT_ZEXT, Wide, Narrow));
  EXPECT_FALSE(entryStackOffset(Func, Wide, Arch::X64, BinaryFormat::ELF));
}

TEST(MedStackAlignment, NativeAddressRoundTripsRetainExactStackCoordinates) {
  for (Arch Architecture : {Arch::X86, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (unsigned Mutation = 0; Mutation != 7; ++Mutation) {
        SCOPED_TRACE(Mutation);
        auto Func = frameWithEntrySP(Architecture);
        auto &Ops = Func.Blocks[0].Ops;
        auto Wide = temp(3, Architecture);
        Wide.Size = 8;
        const auto Result = temp(4, Architecture);
        Ops.push_back(op(NdOp::INT_SUB, temp(2, Architecture),
                         reg(0, Architecture), MedVar::makeConst(32, 4)));
        Ops.push_back(op(NdOp::INT_ZEXT, Wide, temp(2, Architecture)));
        Ops.push_back(
            op(NdOp::SUBBYTES, Result, Wide, MedVar::makeConst(0, 4)));
        if (Mutation == 1)
          Ops.back().Inputs[1].ConstVal = 1;
        else if (Mutation == 2)
          Ops[2].Opcode = NdOp::INT_SEXT;
        else if (Mutation == 3)
          Ops[2].Inputs[0].Size = 8;
        else if (Mutation == 4)
          Ops[2].Dead = true;
        else if (Mutation == 5)
          Ops[2].Output.RenameTag++;
        else if (Mutation == 6)
          Ops.push_back(Ops[2]);
        const auto Expected =
            Mutation ? std::optional<int64_t>() : std::optional<int64_t>(-32);
        EXPECT_EQ(entryStackOffset(Func, Result, Architecture, Format),
                  Expected);
      }
}

TEST(MedStackAlignment, NativeAddressBoundSurvivesUnequalLoopEntries) {
  auto Func = frameWithEntrySP(Arch::X86);
  auto &Ops = Func.Blocks[0].Ops;
  auto Wide = temp(3, Arch::X86);
  Wide.Size = 8;
  const auto Address = temp(2, Arch::X86);
  const auto Narrow = temp(4, Arch::X86);
  const auto Deeper = temp(5, Arch::X86);
  const auto Joined = temp(6, Arch::X86);
  const auto Push = temp(7, Arch::X86);
  const auto Pop = temp(8, Arch::X86);
  auto LoopWide = temp(9, Arch::X86);
  LoopWide.Size = 8;
  const auto Back = temp(10, Arch::X86);
  Ops.push_back(
      op(NdOp::INT_SUB, Address, reg(0, Arch::X86), MedVar::makeConst(32, 4)));
  Ops.push_back(op(NdOp::INT_ZEXT, Wide, Address));
  Ops.push_back(op(NdOp::SUBBYTES, Narrow, Wide, MedVar::makeConst(0, 4)));
  Ops.push_back(op(NdOp::INT_SUB, Deeper, Narrow, MedVar::makeConst(16, 4)));
  Func.Blocks.resize(3);
  Func.Blocks[0].Succs = {1, 2};
  Func.Blocks[2].Id = 2;
  Func.Blocks[2].Preds = {0};
  Func.Blocks[2].Succs = {1};
  auto &Loop = Func.Blocks[1];
  Loop.Id = 1;
  Loop.Preds = {0, 2, 1};
  Loop.Succs = {1};
  PhiNode Phi;
  Phi.Output = Joined;
  Phi.Args = {{0, Narrow}, {2, Deeper}, {1, Back}};
  Loop.Phis.push_back(Phi);
  Loop.Ops = {op(NdOp::INT_SUB, Push, Joined, MedVar::makeConst(4, 4)),
              op(NdOp::INT_ADD, Pop, Push, MedVar::makeConst(4, 4)),
              op(NdOp::INT_ZEXT, LoopWide, Pop),
              op(NdOp::SUBBYTES, Back, LoopWide, MedVar::makeConst(0, 4))};
  EXPECT_FALSE(entryStackOffset(Func, Joined, Arch::X86, BinaryFormat::COFF));
  EXPECT_EQ(entryStackOffsetUpperBounds(Func, {Joined}, Arch::X86,
                                        BinaryFormat::COFF)[0],
            -32);
  Loop.Phis.front().Args[1].second = Narrow;
  EXPECT_EQ(entryStackOffset(Func, Joined, Arch::X86, BinaryFormat::COFF), -32);
  Loop.Ops[2].Opcode = NdOp::INT_SEXT;
  EXPECT_FALSE(entryStackOffsetUpperBounds(Func, {Joined}, Arch::X86,
                                           BinaryFormat::COFF)[0]);
  Loop.Ops[2].Opcode = NdOp::INT_ZEXT;
  Func.Blocks[0].Ops[2].Opcode = NdOp::INT_SEXT;
  EXPECT_FALSE(entryStackOffsetUpperBounds(Func, {Joined}, Arch::X86,
                                           BinaryFormat::COFF)[0]);
}

TEST(MedStackAlignment, PreservesExactAndRoundedARMFrameOffsets) {
  MedFunc Func = frameWithEntrySP();
  auto &Ops = Func.Blocks[0].Ops;
  Ops.push_back(op(NdOp::INT_SUB, temp(2), reg(0), MedVar::makeConst(96, 4)));
  Ops.push_back(
      op(NdOp::INT_AND, temp(3), temp(2), MedVar::makeConst(0xfffffff8, 4)));
  Ops.push_back(op(NdOp::INT_ADD, temp(4), temp(2), MedVar::makeConst(1, 4)));
  Ops.push_back(
      op(NdOp::INT_AND, temp(5), temp(4), MedVar::makeConst(0xfffffff8, 4)));

  simplifyProvenStackAlignment(Func, Arch::ARM, BinaryFormat::MachO);

  EXPECT_EQ(Ops[2].Opcode, NdOp::COPY);
  EXPECT_EQ(Ops[2].NumInputs, 1);
  EXPECT_EQ(Ops[2].Inputs[0], temp(2));
  EXPECT_EQ(Ops[4].Opcode, NdOp::INT_SUB);
  EXPECT_EQ(Ops[4].NumInputs, 2);
  EXPECT_EQ(Ops[4].Inputs[0], temp(4));
  EXPECT_TRUE(Ops[4].Inputs[1].isConst());
  EXPECT_EQ(Ops[4].Inputs[1].ConstVal, 1u);
}

TEST(MedStackAlignment, PositiveNarrowDisplacementsKeepPointerWidthFrames) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (NdOp Opcode : {NdOp::INT_ADD, NdOp::INT_SUB})
      for (uint16_t Bytes : {1, 2, 4, 8}) {
        SCOPED_TRACE(static_cast<unsigned>(Architecture));
        SCOPED_TRACE(static_cast<unsigned>(Opcode));
        SCOPED_TRACE(Bytes);
        const auto Width = getTargetRegInfo(Architecture).PointerSize;
        MedFunc Func = frameWithEntrySP(Architecture);
        auto &Ops = Func.Blocks.front().Ops;
        const MedVar Result = temp(2, Architecture);
        Ops.push_back(op(Opcode, Result, reg(0, Architecture),
                         MedVar::makeConst(64, Bytes)));
        const auto Expected =
            Bytes <= Width
                ? std::optional<int64_t>(Opcode == NdOp::INT_ADD ? 64 : -64)
                : std::nullopt;
        EXPECT_EQ(
            entryStackOffset(Func, Result, Architecture, BinaryFormat::ELF),
            Expected);
        // A high-bit narrow constant must not be mistaken for a signed
        // pointer-width displacement, nor may address provenance be erased.
        Ops.back().Inputs[1] = MedVar::makeConst(~uint64_t{0}, Bytes);
        if (Bytes != Width)
          EXPECT_FALSE(
              entryStackOffset(Func, Result, Architecture, BinaryFormat::ELF));
        Ops.back().Inputs[1] =
            MedVar::makeConst(64, Bytes, ConstantAddressProvenance::Address);
        EXPECT_FALSE(
            entryStackOffset(Func, Result, Architecture, BinaryFormat::ELF));
      }
}

TEST(MedStackAlignment, RejectsUnprovedOrStrongerThanABIAlignment) {
  MedFunc Func = frameWithEntrySP();
  auto &Block = Func.Blocks[0];
  auto &Ops = Block.Ops;
  Ops.push_back(op(NdOp::INT_SUB, temp(2), reg(0), MedVar::makeConst(96, 4)));
  Ops.push_back(
      op(NdOp::INT_AND, temp(3), temp(2), MedVar::makeConst(0xfffffff0, 4)));
  Ops.push_back(
      op(NdOp::INT_AND, temp(4), temp(9), MedVar::makeConst(0xfffffff8, 4)));
  PhiNode Phi;
  Phi.Output = temp(6);
  Phi.Args.push_back({0, temp(2)});
  Block.Phis.push_back(Phi);
  Ops.push_back(
      op(NdOp::INT_AND, temp(7), temp(6), MedVar::makeConst(0xfffffff8, 4)));

  simplifyProvenStackAlignment(Func, Arch::ARM, BinaryFormat::MachO);

  EXPECT_EQ(Ops[2].Opcode, NdOp::INT_AND);
  EXPECT_EQ(Ops[3].Opcode, NdOp::INT_AND);
  EXPECT_EQ(Ops[4].Opcode, NdOp::INT_AND);
}

TEST(MedStackAlignment, RequiresAuthenticatedEntryStackPointer) {
  MedFunc Func = frameWithEntrySP();
  auto &Ops = Func.Blocks[0].Ops;
  Ops.erase(Ops.begin());
  Ops.push_back(
      op(NdOp::INT_AND, temp(2), reg(0), MedVar::makeConst(0xfffffff8, 4)));

  simplifyProvenStackAlignment(Func, Arch::ARM, BinaryFormat::MachO);

  EXPECT_EQ(Ops[0].Opcode, NdOp::INT_AND);
}

TEST(MedStackAlignment, RejectsAnAmbiguousEntryStackDefinition) {
  MedFunc Func = frameWithEntrySP();
  auto &Ops = Func.Blocks[0].Ops;
  Ops.push_back(op(NdOp::COPY, reg(0), temp(9)));
  Ops.push_back(
      op(NdOp::INT_AND, temp(2), reg(0), MedVar::makeConst(0xfffffff8, 4)));

  simplifyProvenStackAlignment(Func, Arch::ARM, BinaryFormat::MachO);

  EXPECT_EQ(Ops[2].Opcode, NdOp::INT_AND);
}

TEST(MedStackAlignment, AllocationNeedsARepresentableWideQuotient) {
  constexpr Arch A = Arch::X64;
  for (int Case : {0, 1, 2}) {
    SCOPED_TRACE(Case);
    auto Func = frameWithEntrySP(A);
    Func.FrameSize = 32;
    auto &Ops = Func.Blocks.front().Ops;
    auto High = temp(10, A), Dividend = temp(11, A), Quotient = temp(12, A);
    High.Size = Dividend.Size = Quotient.Size = 16;
    auto Size = temp(13, A);
    Ops.push_back(
        op(NdOp::INT_SUB, reg(1, A), reg(0, A), MedVar::makeConst(32, 8)));
    Ops.push_back(op(NdOp::INT_LEFT, High,
                     MedVar::makeConst(Case == 2 ? 8 : 0, 16),
                     MedVar::makeConst(64, 16)));
    Ops.push_back(op(NdOp::INT_OR, Dividend, High, MedVar::makeConst(768, 16)));
    Ops.push_back(op(NdOp::INT_DIV, Quotient, Dividend,
                     MedVar::makeConst(Case == 1 ? 0 : 8, 16)));
    Ops.push_back(op(NdOp::SUBBYTES, Size, Quotient, MedVar::makeConst(0, 4)));
    Ops.push_back(op(NdOp::INT_SUB, reg(2, A), reg(1, A), Size));
    simplifyProvenStackAlignment(Func, A, BinaryFormat::ELF);
    EXPECT_EQ(Ops[4].Opcode, NdOp::INT_DIV);
    EXPECT_EQ(Func.FrameSize, Case ? 32 : 128);
    if (Case)
      EXPECT_EQ(Ops.back().Inputs[1], Size);
    else {
      ASSERT_TRUE(Ops.back().Inputs[1].isConst());
      EXPECT_EQ(Ops.back().Inputs[1].ConstVal, 96u);
    }
  }
}

TEST(MedStackAlignment, AllocationReloadRequiresTheSamePrivateStore) {
  constexpr Arch A = Arch::X64;
  for (int Case : {0, 1, 2, 3}) {
    SCOPED_TRACE(Case);
    auto Func = frameWithEntrySP(A);
    Func.FrameSize = 32;
    auto &Ops = Func.Blocks.front().Ops;
    const auto Size = temp(12, A);
    Ops.push_back(
        op(NdOp::INT_SUB, reg(1, A), reg(0, A), MedVar::makeConst(32, 8)));
    Ops.push_back(op(NdOp::STORE, {}, reg(1, A), MedVar::makeConst(80, 8)));
    if (Case == 1)
      Ops.push_back(op(NdOp::STORE, {}, temp(14, A), MedVar::makeConst(8, 4)));
    if (Case == 2)
      Ops.push_back(op(NdOp::CALL, {}, MedVar::makeConst(0x2000, 8)));
    Ops.push_back(op(NdOp::LOAD, Size, reg(Case == 3 ? 0 : 1, A)));
    Ops.push_back(op(NdOp::INT_SUB, reg(2, A), reg(1, A), Size));
    simplifyProvenStackAlignment(Func, A, BinaryFormat::COFF);
    EXPECT_EQ(Ops[2].Opcode, NdOp::STORE);
    EXPECT_EQ(Ops[Ops.size() - 2].Opcode, NdOp::LOAD);
    EXPECT_EQ(Func.FrameSize, Case ? 32 : 112);
    if (Case)
      EXPECT_EQ(Ops.back().Inputs[1], Size);
    else {
      ASSERT_TRUE(Ops.back().Inputs[1].isConst());
      EXPECT_EQ(Ops.back().Inputs[1].ConstVal, 80u);
    }
  }
}

TEST(MedStackAlignment, RealignmentRootsDoNotInventAnEntryDisplacement) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool MaskFirst : {false, true}) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(static_cast<int>(Format));
        SCOPED_TRACE(MaskFirst);
        MedFunc Func = frameWithEntrySP(Architecture);
        auto &Ops = Func.Blocks[0].Ops;
        const uint16_t Width = getTargetRegInfo(Architecture).PointerSize;
        Ops.push_back(op(NdOp::INT_SUB, reg(1, Architecture),
                         reg(0, Architecture),
                         MedVar::makeConst(Width, Width)));
        const auto Mask =
            MedVar::makeConst(Width == 4 ? uint64_t{0xffffffc0} : uint64_t(-64),
                              Width, ConstantAddressProvenance::Scalar);
        Ops.push_back(op(NdOp::INT_AND, reg(2, Architecture),
                         MaskFirst ? Mask : reg(1, Architecture),
                         MaskFirst ? reg(1, Architecture) : Mask));
        const auto Roots =
            entryStackRealignmentRoots(Func, Architecture, Format);
        ASSERT_EQ(Roots.size(), 1u);
        EXPECT_EQ(Roots.front(), reg(2, Architecture));
        EXPECT_FALSE(
            entryStackOffset(Func, Roots.front(), Architecture, Format));
        simplifyProvenStackAlignment(Func, Architecture, Format);
        EXPECT_EQ(Ops.back().Opcode, NdOp::INT_AND);
      }
}

TEST(MedStackAlignment, PrivateSlotsShareAnOriginAndACompleteExtent) {
  constexpr Arch A = Arch::X86;
  MedFunc Func = frameWithEntrySP(A);
  auto &Ops = Func.Blocks.front().Ops;
  const auto Word = MedVar::makeConst(4, 4);
  Ops.push_back(op(NdOp::INT_SUB, reg(1, A), reg(0, A), Word));
  Ops.push_back(op(NdOp::INT_AND, reg(2, A), reg(1, A),
                   MedVar::makeConst(0xfffffff0, 4)));
  Ops.push_back(op(NdOp::INT_SUB, temp(1, A), reg(2, A), Word));
  Ops.push_back(op(NdOp::INT_SUB, temp(2, A), reg(2, A), Word));
  Ops.push_back(op(NdOp::INT_AND, reg(3, A), reg(2, A),
                   MedVar::makeConst(0xffffffe0, 4)));
  Ops.push_back(op(NdOp::INT_SUB, temp(3, A), reg(3, A), Word));

  EntryStackOffsetProof Proof(Func, A, BinaryFormat::ELF);
  EXPECT_FALSE(Proof.offset(temp(1, A)));
  EXPECT_TRUE(Proof.samePrivateSlot(temp(1, A), temp(2, A), 4));
  EXPECT_FALSE(Proof.samePrivateSlot(temp(1, A), temp(3, A), 4));
  EXPECT_FALSE(Proof.samePrivateSlot(temp(1, A), reg(2, A), 4));
  EXPECT_FALSE(Proof.samePrivateSlot(temp(1, A), temp(2, A), 16));
  EXPECT_TRUE(Proof.samePrivateSlot(reg(1, A), reg(1, A), 4));
  EXPECT_FALSE(Proof.samePrivateSlot(reg(1, A), reg(1, A), 5));
  EXPECT_FALSE(Proof.samePrivateSlot(reg(1, A), reg(1, A), 0));
  EXPECT_FALSE(Proof.samePrivateSlot(reg(0, A), reg(0, A), 4));
}

TEST(MedStackAlignment, RejectsUnownedOrMalformedRealignmentRoots) {
  for (unsigned Mutation = 0; Mutation != 20; ++Mutation) {
    SCOPED_TRACE(Mutation);
    MedFunc Func = frameWithEntrySP(Arch::X86);
    auto &Block = Func.Blocks.front();
    Block.Ops.push_back(op(NdOp::INT_SUB, reg(1, Arch::X86), reg(0, Arch::X86),
                           MedVar::makeConst(4, 4)));
    Block.Ops.push_back(op(NdOp::INT_AND, reg(2, Arch::X86), reg(1, Arch::X86),
                           MedVar::makeConst(0xfffffff8, 4)));
    auto &Align = Block.Ops.back();
    switch (Mutation) {
    case 0:
      Block.Ops.erase(Block.Ops.begin());
      break;
    case 1:
      Align.Output.Size = 2;
      break;
    case 2:
      Align.Inputs[0].Size = 2;
      break;
    case 3:
      Align.Inputs[1].ConstVal = 0xfffffff5;
      break;
    case 4:
      Align.Inputs[1].Provenance = ConstantAddressProvenance::DataAddress;
      break;
    case 5:
      Align.Inputs[1].Size = 8;
      break;
    case 6:
      Align.Output.TheArch = Arch::ARM;
      break;
    case 7:
      Block.Ops[1].Inputs[0].TheArch = Arch::ARM;
      break;
    case 8:
      Align.Output.RegOff = getTargetRegInfo(Arch::X86).FramePointer;
      break;
    case 9:
      Block.Ops.push_back(Align);
      break;
    case 10:
      Block.Preds.push_back(0);
      break;
    case 11:
      Block.Succs.push_back(0);
      break;
    case 12:
      Align.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      break;
    case 13:
      Align.MemoryOrdering = NdMemoryOrdering::Relaxed;
      break;
    case 14:
      Align.Inputs[0] = temp(99, Arch::X86);
      break;
    case 15:
      Align.Inputs[1].ConstVal = 0;
      break;
    case 16: {
      MedBlock Other = Block;
      Other.Id = 1;
      Func.Blocks.push_back(std::move(Other));
      break;
    }
    case 17:
      Block.Ops.front().MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      break;
    case 18:
      std::swap(Block.Ops[1], Block.Ops[2]);
      break;
    case 19:
      Block.Ops[1].Inputs[0].RenameTag = 1;
      break;
    }
    EXPECT_TRUE(entryStackRealignmentRoots(Func, Arch::X86, BinaryFormat::COFF)
                    .empty());
  }
}

TEST(MedStackAlignment, RegistrationRootsKeepDistinctRuntimeStackCoordinates) {
  MedFunc Func = frameWithEntrySP(Arch::X86);
  MedBlock Runtime;
  Runtime.Id = 1;
  Runtime.StartAddr = 0x1100;
  auto FP = reg(1, Arch::X86);
  FP.Id = 2;
  FP.RegOff = getTargetRegInfo(Arch::X86).FramePointer;
  auto IncomingFP = FP;
  IncomingFP.SSAVer = 0;
  auto Frame = op(NdOp::COPY, FP, IncomingFP);
  Frame.RegistrationRoot = MedOp::RegistrationRootKind::EstablishedFramePointer;
  Runtime.Ops.push_back(Frame);
  auto Callback = op(NdOp::COPY, reg(1, Arch::X86), reg(0, Arch::X86));
  Callback.RegistrationRoot = MedOp::RegistrationRootKind::CallbackStackPointer;
  Runtime.Ops.push_back(Callback);
  auto Resume = op(NdOp::COPY, reg(2, Arch::X86), reg(0, Arch::X86));
  Resume.RegistrationRoot = MedOp::RegistrationRootKind::RestoredStackPointer;
  Resume.RegistrationStackOffset = -28;
  Runtime.Ops.push_back(Resume);
  Runtime.Ops.push_back(op(NdOp::INT_AND, temp(3, Arch::X86), Callback.Output,
                           MedVar::makeConst(0xfffffffc, 4)));
  Runtime.Ops.push_back(op(NdOp::INT_AND, temp(4, Arch::X86), Resume.Output,
                           MedVar::makeConst(0xfffffffc, 4)));
  Func.Blocks.push_back(std::move(Runtime));

  EXPECT_EQ(entryStackOffset(Func, FP, Arch::X86, BinaryFormat::COFF), -4);
  EXPECT_EQ(
      entryStackOffset(Func, Resume.Output, Arch::X86, BinaryFormat::COFF),
      -32);
  EXPECT_FALSE(
      entryStackOffset(Func, Callback.Output, Arch::X86, BinaryFormat::COFF));
  EXPECT_FALSE(
      entryStackOffset(Func, Resume.Output, Arch::X86, BinaryFormat::ELF));
  simplifyProvenStackAlignment(Func, Arch::X86, BinaryFormat::COFF);
  EXPECT_EQ(Func.Blocks[1].Ops[3].Opcode, NdOp::INT_AND);
  EXPECT_EQ(Func.Blocks[1].Ops[4].Opcode, NdOp::COPY);
}

TEST(MedStackAlignment, RejectsMalformedRegistrationRootCarriers) {
  auto Root = op(NdOp::COPY, reg(1, Arch::X86), reg(0, Arch::X86));
  Root.RegistrationRoot = MedOp::RegistrationRootKind::RestoredStackPointer;
  Root.RegistrationStackOffset = -28;
  ASSERT_TRUE(hasValidRegistrationRootShape(Root));
  for (unsigned Mutation = 0; Mutation != 12; ++Mutation) {
    auto Bad = Root;
    switch (Mutation) {
    case 0:
      Bad.OriginSeq = 0;
      break;
    case 1:
      Bad.Output.Size = 8;
      break;
    case 2:
      Bad.Inputs[0].RegOff = getTargetRegInfo(Arch::X86).FramePointer;
      break;
    case 3:
      Bad.Output.TheArch = Arch::X64;
      break;
    case 4:
      Bad.RegistrationStackOffset = -4;
      break;
    case 5:
      Bad.RegistrationStackOffset = INT32_MIN;
      break;
    case 6:
      Bad.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      break;
    case 7:
      Bad.Opcode = NdOp::INT_ADD;
      break;
    case 8:
      Bad.RegistrationRoot = MedOp::RegistrationRootKind::None;
      break;
    case 9:
      ++Bad.Inputs[0].Id;
      break;
    case 10:
      Bad.Inputs[0].SSAVer = 1;
      break;
    case 11:
      Bad.Inputs[0].RenameTag = 1;
      break;
    }
    EXPECT_FALSE(hasValidRegistrationRootShape(Bad)) << Mutation;
    EXPECT_FALSE(registrationRootEntryStackOffset(Bad)) << Mutation;
  }
}

TEST(MedStackAlignment, HonorsEntryResiduesOnOtherArchitectures) {
  struct Case {
    Arch Architecture;
    BinaryFormat Format;
    uint64_t EntrySubtract;
    uint64_t Mask;
  };
  const Case Cases[] = {
      {Arch::X64, BinaryFormat::COFF, 8, UINT64_C(0xfffffffffffffff0)},
      {Arch::X86, BinaryFormat::MachO, 12, UINT32_C(0xfffffff0)},
      {Arch::AArch64, BinaryFormat::ELF, 16, UINT64_C(0xfffffffffffffff0)},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(static_cast<int>(C.Architecture));
    MedFunc Func = frameWithEntrySP(C.Architecture);
    auto &Ops = Func.Blocks[0].Ops;
    const uint16_t Width = getTargetRegInfo(C.Architecture).PointerSize;
    Ops.push_back(op(NdOp::INT_SUB, temp(2, C.Architecture),
                     reg(0, C.Architecture),
                     MedVar::makeConst(C.EntrySubtract, Width)));
    Ops.push_back(op(NdOp::INT_AND, temp(3, C.Architecture),
                     temp(2, C.Architecture),
                     MedVar::makeConst(C.Mask, Width)));
    Ops.push_back(op(NdOp::INT_SUB, temp(4, C.Architecture),
                     reg(0, C.Architecture),
                     MedVar::makeConst(C.EntrySubtract - 1, Width)));
    Ops.push_back(op(NdOp::INT_AND, temp(5, C.Architecture),
                     temp(4, C.Architecture),
                     MedVar::makeConst(C.Mask, Width)));

    simplifyProvenStackAlignment(Func, C.Architecture, C.Format);

    EXPECT_EQ(Ops[2].Opcode, NdOp::COPY);
    EXPECT_EQ(Ops[4].Opcode, NdOp::INT_SUB);
    EXPECT_EQ(Ops[4].Inputs[1].ConstVal, 1u);
  }
}

TEST(MedStackAlignment, TheKernelEntersAProcessAligned) {
  // x86-64 `_start` pops argc and aligns the stack under argv.  A call would
  // have entered at 8 mod 16, where that mask clears nothing; the kernel
  // enters a System V process 16-byte aligned, where it clears eight bytes.
  // i386 code is only promised sixteen at that entry.
  struct Case {
    Arch Architecture;
    StackEntryKind Entry;
    NdOp Simplified;
  };
  const Case Cases[] = {
      {Arch::X64, StackEntryKind::Call, NdOp::COPY},
      {Arch::X64, StackEntryKind::ProcessEntry, NdOp::INT_SUB},
      {Arch::X86, StackEntryKind::Call, NdOp::INT_AND},
      {Arch::X86, StackEntryKind::ProcessEntry, NdOp::INT_SUB},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(static_cast<int>(C.Architecture) * 2 +
                 static_cast<int>(C.Entry));
    MedFunc Func = frameWithEntrySP(C.Architecture);
    auto &Ops = Func.Blocks[0].Ops;
    const uint16_t Width = getTargetRegInfo(C.Architecture).PointerSize;
    const uint64_t Mask =
        Width == 8 ? UINT64_C(0xfffffffffffffff0) : UINT64_C(0xfffffff0);
    Ops.push_back(op(NdOp::INT_ADD, temp(2, C.Architecture),
                     reg(0, C.Architecture), MedVar::makeConst(Width, Width)));
    Ops.push_back(op(NdOp::INT_AND, temp(3, C.Architecture),
                     temp(2, C.Architecture), MedVar::makeConst(Mask, Width)));

    simplifyProvenStackAlignment(Func, C.Architecture, BinaryFormat::ELF,
                                 C.Entry);

    EXPECT_EQ(Ops[2].Opcode, C.Simplified);
    if (C.Simplified == NdOp::INT_SUB) {
      EXPECT_EQ(Ops[2].Inputs[0], temp(2, C.Architecture));
      EXPECT_EQ(Ops[2].Inputs[1].ConstVal, Width);
    }
  }
}

TEST(MedStackAlignment, AnEntryPointThatReturnsWasCalled) {
  // `_start` cannot return: the kernel left no return address.  A test
  // harness linking a function to the image's entry calls it, and it returns.
  MedFunc Start = frameWithEntrySP(Arch::X64);
  MedFunc Called = frameWithEntrySP(Arch::X64);
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Called.Blocks[0].Ops.push_back(Return);

  EXPECT_EQ(functionEntryKind(Start, StackEntryKind::ProcessEntry),
            StackEntryKind::ProcessEntry);
  EXPECT_EQ(functionEntryKind(Called, StackEntryKind::ProcessEntry),
            StackEntryKind::Call);
  EXPECT_EQ(functionEntryKind(Start, StackEntryKind::Call),
            StackEntryKind::Call);
}

TEST(MedStackAlignment, AJoinHoldsTheOffsetEveryWayInAgreesOn) {
  // An x86 filter reads its frame through the EBP a join merges.  The join
  // holds an offset when every way in brings it, a way back through the join
  // included; a loop that moves the pointer holds none.
  for (bool Moves : {false, true}) {
    SCOPED_TRACE(Moves);
    MedFunc Func = frameWithEntrySP(Arch::X86);
    Func.Blocks[0].Ops.push_back(op(NdOp::INT_SUB, temp(2, Arch::X86),
                                    reg(0, Arch::X86),
                                    MedVar::makeConst(8, 4)));
    MedBlock Loop;
    Loop.Id = 1;
    Loop.StartAddr = 0x1010;
    PhiNode Join;
    Join.Output = temp(5, Arch::X86);
    Join.Args.push_back({0, temp(2, Arch::X86)});
    Join.Args.push_back({1, temp(6, Arch::X86)});
    Loop.Phis.push_back(Join);
    Loop.Ops.push_back(
        Moves ? op(NdOp::INT_ADD, temp(6, Arch::X86), temp(5, Arch::X86),
                   MedVar::makeConst(8, 4))
              : op(NdOp::COPY, temp(6, Arch::X86), temp(5, Arch::X86)));
    Func.Blocks.push_back(std::move(Loop));

    const auto Offset = entryStackOffset(Func, temp(5, Arch::X86), Arch::X86,
                                         BinaryFormat::COFF);
    if (Moves) {
      EXPECT_FALSE(Offset.has_value());
    } else {
      ASSERT_TRUE(Offset.has_value());
      EXPECT_EQ(*Offset, -8);
    }
  }
}

TEST(MedStackAlignment, EntryLiveInQueriesKeepExactRegisterOccurrences) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      MedFunc Func = frameWithEntrySP(Architecture);
      MedVar Entry = reg(0, Architecture);
      Entry.RenameTag = 7;
      Func.Blocks[0].Ops[0] = op(NdOp::COPY, Entry, Entry);
      MedVar Narrow = Entry;
      Narrow.Size /= 2;
      MedVar OtherArch = Entry;
      OtherArch.TheArch = Architecture == Arch::X64 ? Arch::AArch64 : Arch::X64;
      MedVar OtherName = Entry;
      OtherName.RenameTag = 8;
      MedVar OtherRegister = Entry;
      ++OtherRegister.RegOff;
      MedVar OtherVersion = Entry;
      ++OtherVersion.SSAVer;
      MedVar OtherId = Entry;
      ++OtherId.Id;
      Func.Blocks[0].Ops.push_back(
          op(NdOp::COPY, OtherId, temp(10, Architecture)));
      std::vector<MedVar> Values = {Narrow,        OtherArch,    OtherName,
                                    OtherRegister, OtherVersion, OtherId,
                                    Entry,         Entry};
      std::vector<std::optional<int64_t>> Expected = {std::nullopt,
                                                      std::nullopt,
                                                      std::nullopt,
                                                      std::nullopt,
                                                      std::nullopt,
                                                      std::nullopt,
                                                      0,
                                                      0};
      for (bool Reversed : {false, true}) {
        SCOPED_TRACE(Reversed);
        if (Reversed) {
          std::reverse(Values.begin(), Values.end());
          std::reverse(Expected.begin(), Expected.end());
        }
        EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                  Expected);
        for (size_t I = 0; I < Values.size(); ++I) {
          SCOPED_TRACE(I);
          EXPECT_EQ(entryStackOffset(Func, Values[I], Architecture, Format),
                    Expected[I]);
        }
      }
    }
  }
}

TEST(MedStackAlignment, VersionZeroPhiCyclesDoNotInventAnEntryOrigin) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(testing::Message() << static_cast<int>(Architecture) << ":"
                                      << static_cast<int>(Format));
      auto Func = frameWithEntrySP(Architecture);
      auto &Block = Func.Blocks.front();
      Block.Ops.clear();
      PhiNode First;
      First.Output = reg(0, Architecture);
      First.Args = {{0, reg(1, Architecture)}};
      PhiNode Second;
      Second.Output = reg(1, Architecture);
      Second.Args = {{0, reg(0, Architecture)}};
      Block.Phis = {First, Second};
      const std::vector<MedVar> Values{First.Output, Second.Output};
      const std::vector<std::optional<int64_t>> Missing(Values.size());
      EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format), Missing);
      EXPECT_EQ(entryStackOffsetUpperBounds(Func, Values, Architecture, Format),
                Missing);
      for (const auto &Range :
           entryStackOffsetRanges(Func, Values, Architecture, Format))
        EXPECT_FALSE(Range);
      for (const auto &Residue :
           entryStackOffsetResidues(Func, Values, Architecture, Format, 16))
        EXPECT_FALSE(Residue);

      // Removing the definitions leaves a genuine unversioned SSA live-in.
      Block.Phis.clear();
      EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                (std::vector<std::optional<int64_t>>{0, std::nullopt}));
    }
  }
}

TEST(MedStackAlignment, EntryStackQueriesRejectUnauthenticatedMarkers) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      for (unsigned Mutation = 0; Mutation != 9; ++Mutation) {
        SCOPED_TRACE(Mutation);
        MedFunc Func = frameWithEntrySP(Architecture);
        MedVar Entry = reg(0, Architecture);
        MedBlock Other;
        Other.Id = 1;
        Other.StartAddr = 0x1010;
        auto &Ops = Func.Blocks[0].Ops;
        switch (Mutation) {
        case 0:
          Func.Entry = 0x2000;
          break;
        case 1:
          Other.StartAddr = Func.Entry;
          break;
        case 2:
          Other.StartAddr = Func.Entry;
          Func.Blocks[0].StartAddr = 0x2000;
          break;
        case 3:
          Ops.insert(Ops.begin(), op(NdOp::INT_ADD, temp(11, Architecture),
                                     temp(12, Architecture),
                                     MedVar::makeConst(1, Entry.Size)));
          break;
        case 4:
          Ops[0].Inputs[0].RenameTag = 1;
          break;
        case 5:
          Ops[0].addInput(MedVar::makeConst(0, Entry.Size));
          break;
        case 6:
          Ops[0].NumInputs = 0;
          break;
        case 7:
          Other.Ops.push_back(op(NdOp::COPY, Entry, Entry));
          break;
        case 8:
          ++Entry.SSAVer;
          Ops[0] = op(NdOp::COPY, Entry, Entry);
          break;
        }
        Func.Blocks.push_back(std::move(Other));
        EXPECT_FALSE(entryStackOffset(Func, Entry, Architecture, Format));
        EXPECT_EQ(
            entryStackOffsets(Func, {Entry, Entry}, Architecture, Format),
            (std::vector<std::optional<int64_t>>{std::nullopt, std::nullopt}));
      }
    }
  }
}

TEST(MedStackAlignment,
     EntryStackQueriesDistinguishUndefinedSPFromPhiDefinitions) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      for (bool WithJoin : {false, true}) {
        SCOPED_TRACE(WithJoin);
        MedFunc Func = frameWithEntrySP(Architecture);
        Func.Blocks[0].Ops.clear();
        const MedVar Entry = reg(0, Architecture);
        if (WithJoin) {
          PhiNode Join;
          Join.Output = Entry;
          Join.Args = {{0, temp(20, Architecture)}};
          Func.Blocks[0].Phis.push_back(std::move(Join));
        }
        // A PHI is a first definition, even at SSA version zero. Its unknown
        // input cannot establish the entry stack pointer.
        const std::optional<int64_t> Expected =
            WithJoin ? std::nullopt : std::optional<int64_t>{0};
        EXPECT_EQ(entryStackOffset(Func, Entry, Architecture, Format),
                  Expected);
        EXPECT_EQ(entryStackOffsets(Func, {Entry, Entry}, Architecture, Format),
                  (std::vector<std::optional<int64_t>>{Expected, Expected}));
        EXPECT_EQ(
            entryStackOffsetUpperBounds(Func, {Entry}, Architecture, Format),
            (std::vector<std::optional<int64_t>>{Expected}));
        const auto Ranges =
            entryStackOffsetRanges(Func, {Entry}, Architecture, Format);
        ASSERT_EQ(Ranges.size(), 1u);
        EXPECT_EQ(bool(Ranges.front()), !WithJoin);
        if (Ranges.front()) {
          EXPECT_EQ(Ranges.front()->Min, 0);
          EXPECT_EQ(Ranges.front()->Max, 0);
        }
        EXPECT_EQ(
            entryStackOffsetResidues(Func, {Entry}, Architecture, Format, 16),
            (std::vector<std::optional<uint64_t>>{
                WithJoin ? std::nullopt : std::optional<uint64_t>{0}}));
      }
    }
  }
}

TEST(MedStackAlignment, EntryStackQueriesReauthenticateAfterMutation) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      MedFunc Func = frameWithEntrySP(Architecture);
      const MedVar Entry = reg(0, Architecture);
      auto Expect = [&](std::optional<int64_t> Expected) {
        EXPECT_EQ(entryStackOffset(Func, Entry, Architecture, Format),
                  Expected);
        EXPECT_EQ(entryStackOffsets(Func, {Entry, Entry}, Architecture, Format),
                  (std::vector<std::optional<int64_t>>{Expected, Expected}));
      };
      Expect(0);
      Func.Blocks[0].Ops[0].Inputs[0].RenameTag = 1;
      Expect(std::nullopt);
      Func.Blocks[0].Ops[0].Inputs[0] = Entry;
      Expect(0);
      Func.Entry = 0x2000;
      Expect(std::nullopt);
      Func.Entry = Func.Blocks[0].StartAddr;
      Expect(0);
    }
  }
}

TEST(MedStackAlignment, BatchedQueriesRestoreStateAfterCyclesAndDepthRefusals) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
      MedFunc Func = frameWithEntrySP(Architecture);
      Func.Blocks[0].Ops.push_back(op(NdOp::INT_SUB, temp(2, Architecture),
                                      reg(0, Architecture),
                                      MedVar::makeConst(8, Width)));
      MedBlock Loop;
      Loop.Id = 1;
      Loop.StartAddr = 0x1010;
      for (int Id : {5, 7}) {
        PhiNode Join;
        Join.Output = temp(Id, Architecture);
        Join.Args = {{0, temp(2, Architecture)},
                     {1, temp(Id + 1, Architecture)}};
        Loop.Phis.push_back(std::move(Join));
        Loop.Ops.push_back(
            Id == 5 ? op(NdOp::COPY, temp(Id + 1, Architecture),
                         temp(Id, Architecture))
                    : op(NdOp::INT_ADD, temp(Id + 1, Architecture),
                         temp(Id, Architecture), MedVar::makeConst(1, Width)));
      }
      PhiNode Mixed;
      Mixed.Output = temp(9, Architecture);
      Mixed.Args = {{0, temp(5, Architecture)}, {1, temp(7, Architecture)}};
      Loop.Phis.push_back(std::move(Mixed));
      // Multiple definitions stay ambiguous, independently of a previous
      // query's accepted loop assumption or depth refusal.
      Loop.Ops.push_back(
          op(NdOp::COPY, temp(13, Architecture), reg(0, Architecture)));
      Loop.Ops.push_back(
          op(NdOp::COPY, temp(13, Architecture), temp(2, Architecture)));
      // Joins nest their proofs; copies and displacements do not.
      MedVar Deep = reg(0, Architecture);
      for (unsigned I = 0; I <= limits::ir::kMedStackAlignmentResolveDepthLimit;
           ++I) {
        PhiNode Next;
        Next.Output = temp(100 + I, Architecture);
        // The second way in is cheap: only depth, not work, refuses.
        Next.Args = {{0, Deep}, {1, reg(0, Architecture)}};
        Loop.Phis.push_back(Next);
        Deep = Next.Output;
      }
      Loop.Ops.push_back(unmasked(temp(14, Architecture), Deep));
      Deep = temp(14, Architecture);
      Func.Blocks.push_back(std::move(Loop));
      MedVar Narrow = temp(2, Architecture);
      Narrow.Size /= 2;
      std::vector<MedVar> Values = {temp(5, Architecture),
                                    temp(9, Architecture),
                                    Narrow,
                                    temp(12, Architecture),
                                    temp(13, Architecture),
                                    temp(7, Architecture),
                                    temp(5, Architecture),
                                    Deep,
                                    temp(100, Architecture),
                                    Deep,
                                    reg(0, Architecture),
                                    temp(2, Architecture)};
      std::vector<std::optional<int64_t>> Expected = {-8,
                                                      std::nullopt,
                                                      std::nullopt,
                                                      std::nullopt,
                                                      std::nullopt,
                                                      std::nullopt,
                                                      -8,
                                                      std::nullopt,
                                                      0,
                                                      std::nullopt,
                                                      0,
                                                      -8};
      for (bool Reversed : {false, true}) {
        SCOPED_TRACE(Reversed);
        if (Reversed) {
          std::reverse(Values.begin(), Values.end());
          std::reverse(Expected.begin(), Expected.end());
        }
        const auto Offsets =
            entryStackOffsets(Func, Values, Architecture, Format);
        ASSERT_EQ(Offsets.size(), Expected.size());
        for (size_t I = 0; I < Values.size(); ++I) {
          SCOPED_TRACE(I);
          EXPECT_EQ(Offsets[I], Expected[I]);
          EXPECT_EQ(entryStackOffset(Func, Values[I], Architecture, Format),
                    Expected[I]);
        }
      }
    }
  }
}

TEST(MedStackAlignment, InterlockingLoopsRestoreEachOutgoingStackWord) {
  // The entry of a cold continuation has its own backedge. Several
  // conditional calls push one stack word, pop it and rejoin the loop.
  // The exit reads a word of the parent's frame, not an outgoing argument.
  for (Arch A : {Arch::X64, Arch::X86})
    for (bool Reverse : {false, true})
      for (bool Balanced : {true, false}) {
        auto F = frameWithEntrySP(A);
        const auto Entry = reg(0, A);
        const auto Width = Entry.Size;
        const auto Outer = reg(1, A);
        const auto Inner = reg(2, A);
        const auto Back = reg(11, A);
        auto Join = [&](MedVar Output, std::initializer_list<MedVar> Values) {
          auto &B = F.Blocks.emplace_back();
          B.Id = F.Blocks.size() - 1;
          auto &Phi = B.Phis.emplace_back();
          Phi.Output = Output;
          int Pred = 0;
          for (const auto &V : Values)
            Phi.Args.emplace_back(Pred++, V);
          if (Reverse)
            std::reverse(Phi.Args.begin(), Phi.Args.end());
        };
        Join(Outer, {Entry, Back, Back, Back});
        Join(Inner, {Outer, Back, Back, Back, Back});
        auto Before = Inner;
        for (unsigned I = 0; I != 3; ++I) {
          const auto Pushed = reg(3 + I * 3, A);
          const auto Restored = reg(4 + I * 3, A);
          const auto After = reg(5 + I * 3, A);
          auto &Ops = F.Blocks.back().Ops;
          Ops.push_back(op(NdOp::INT_SUB, Pushed, Before,
                           MedVar::makeConst(Width, Width)));
          Ops.push_back(
              op(NdOp::INT_ADD, temp(I, A), Pushed,
                 MedVar::makeConst(!Balanced && I == 1 ? Width * 2 : Width,
                                   Width)));
          Ops.push_back(op(NdOp::COPY, Restored, temp(I, A)));
          Join(After, {Before, Restored, Restored});
          Before = After;
        }
        MedEntryStackOffsets Offsets(F, A, BinaryFormat::ELF);
        for (const auto &V : {Inner, Outer, Back, Inner}) {
          SCOPED_TRACE(V.display());
          EXPECT_EQ(Offsets.queryCyclicSP(V),
                    Balanced ? std::optional<int64_t>(0) : std::nullopt);
        }
      }
}

TEST(MedStackAlignment, CyclicStackInputsRequireAnOriginAndEveryIntermediate) {
  for (Arch A : {Arch::X64, Arch::X86}) {
    auto F = frameWithEntrySP(A);
    const auto Width = reg(0, A).Size;
    auto &B = F.Blocks.emplace_back();
    B.Id = 1;
    const auto Seed = reg(1, A), Join = reg(2, A), Back = reg(3, A);
    const auto Max = Width == 8 ? INT64_MAX : INT32_MAX;
    F.Blocks.front().Ops.push_back(
        op(NdOp::INT_ADD, Seed, reg(0, A), MedVar::makeConst(Max, Width)));
    B.Phis.push_back({Join, {{0, Seed}, {1, Back}}});
    B.Ops.push_back(
        op(NdOp::INT_ADD, temp(0, A), Join, MedVar::makeConst(1, Width)));
    B.Ops.push_back(
        op(NdOp::INT_SUB, Back, temp(0, A), MedVar::makeConst(1, Width)));
    auto Offset = [&] {
      return MedEntryStackOffsets(F, A, BinaryFormat::ELF).queryCyclicSP(Join);
    };
    EXPECT_FALSE(Offset()); // +1 wraps before the cancelling -1.
    F.Blocks.front().Ops.back().Inputs[1] = MedVar::makeConst(16, Width);
    EXPECT_EQ(Offset(), 16);
    B.Phis.front().Args.emplace_back(2, reg(4, A));
    B.Phis.push_back({reg(4, A), {{2, reg(4, A)}}});
    EXPECT_FALSE(Offset()); // An independent, unseeded cycle.
    B.Phis.back().Args.emplace_back(0, Seed);
    EXPECT_EQ(Offset(), 16);
    B.Phis.back().Args.emplace_back(1, reg(0, A));
    EXPECT_FALSE(Offset()); // A different offset on one path.
  }
}

TEST(MedStackAlignment, InterlockingPhiLoopsShareAllIncomingStackOrigins) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Reversed : {false, true})
        for (unsigned Case = 0; Case != 5; ++Case) {
          SCOPED_TRACE(testing::Message() << static_cast<int>(Architecture)
                                          << ":" << static_cast<int>(Format)
                                          << ":" << Reversed << ":" << Case);
          auto Func = frameWithEntrySP(Architecture);
          const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
          const auto Entry = reg(0, Architecture);
          const auto Initial = reg(1, Architecture);
          const auto Restored = reg(2, Architecture);
          const auto A = reg(3, Architecture);
          const auto B = reg(4, Architecture);
          const auto C = reg(5, Architecture);
          const auto D = reg(6, Architecture);
          auto &Ops = Func.Blocks[0].Ops;
          Ops.push_back(
              op(NdOp::INT_SUB, Initial, Entry, MedVar::makeConst(64, Width)));
          Ops.push_back(op(NdOp::INT_SUB, Restored, Entry,
                           MedVar::makeConst(Case == 1 ? 72 : 64, Width)));
          if (Case == 2)
            Ops.back().Inputs[0] = MedVar::makeUnspecified(Width, Architecture);
          // Model the ordinary loop and the independently restored SEH arm:
          // A = phi(initial, C), B = phi(A, restored, D), C = phi(B, D),
          // D = phi(C, restored). Every loop header needs the same invariant.
          const std::vector<std::pair<MedVar, std::vector<MedVar>>> Joins = {
              {A, {Case == 3 ? D : Initial, C}},
              {B, {A, Case == 3 ? C : Restored, D}},
              {C, {B, D}},
              {D, {C, Case == 3 ? A : Restored}}};
          for (const auto &[Output, Inputs] : Joins) {
            MedBlock Block;
            Block.Id = Func.Blocks.size();
            Block.StartAddr = 0x1000 + 16 * Block.Id;
            PhiNode Phi;
            Phi.Output = Output;
            for (size_t I = 0; I < Inputs.size(); ++I)
              Phi.Args.emplace_back(I, Inputs[I]);
            if (Case == 4 && Output == D)
              Phi.Args.back().second.Size /= 2;
            Block.Phis.push_back(std::move(Phi));
            Func.Blocks.push_back(std::move(Block));
          }
          Func.Blocks.back().Ops.push_back(op(NdOp::INT_ADD,
                                              temp(20, Architecture), C,
                                              MedVar::makeConst(16, Width)));
          if (Reversed)
            std::reverse(Func.Blocks.begin() + 1, Func.Blocks.end());
          const std::vector<MedVar> Values{
              A, B, C, D, temp(20, Architecture), Entry, Initial};
          const std::optional<int64_t> Stack =
              Case ? std::nullopt : std::optional<int64_t>(-64);
          const std::vector<std::optional<int64_t>> Expected{
              Stack,
              Stack,
              Stack,
              Stack,
              Case ? std::nullopt : std::optional<int64_t>(-48),
              0,
              -64};
          EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                    Expected);
          for (size_t I = 0; I < Values.size(); ++I)
            EXPECT_EQ(entryStackOffset(Func, Values[I], Architecture, Format),
                      Expected[I]);
        }
}

TEST(MedStackAlignment, ReusedJoinKeepsTheDepthOfItsNestedInputs) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      MedFunc Func = frameWithEntrySP(Architecture);
      MedBlock Block;
      Block.Id = 1;
      Block.StartAddr = 0x1010;
      PhiNode Join;
      Join.Output = temp(100, Architecture);
      Join.Args = {{0, reg(0, Architecture)}, {1, reg(0, Architecture)}};
      Block.Phis.push_back(Join);
      MedVar WithinLimit = Join.Output;
      for (unsigned I = 1; I < limits::ir::kMedStackAlignmentResolveDepthLimit;
           ++I) {
        PhiNode Next;
        Next.Output = temp(200 + I, Architecture);
        // The second way in is cheap: only depth, not work, refuses.
        Next.Args = {{0, WithinLimit}, {1, reg(0, Architecture)}};
        Block.Phis.push_back(Next);
        WithinLimit = Next.Output;
      }
      const MedVar Previous = temp(101, Architecture);
      Block.Ops.push_back(unmasked(Previous, WithinLimit));
      Func.Blocks.push_back(std::move(Block));
      // The shallow query can be reused at the last valid depth, but its
      // incoming SP still needs one more level than a deeper use permits.
      std::vector<MedVar> Values{Join.Output, WithinLimit, Previous,
                                 Join.Output, Previous};
      std::vector<std::optional<int64_t>> Expected{0, 0, std::nullopt, 0,
                                                   std::nullopt};
      for (bool Reversed : {false, true}) {
        SCOPED_TRACE(Reversed);
        if (Reversed) {
          std::reverse(Values.begin(), Values.end());
          std::reverse(Expected.begin(), Expected.end());
        }
        EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                  Expected);
        for (size_t I = 0; I < Values.size(); ++I)
          EXPECT_EQ(entryStackOffset(Func, Values[I], Architecture, Format),
                    Expected[I]);
      }
    }
  }
}

TEST(MedStackAlignment, SharedJoinsKeepThePerQueryWorkLimit) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      MedFunc Func = frameWithEntrySP(Architecture);
      MedVar Previous = reg(0, Architecture);
      MedVar WithinBudget;
      // Fifteen shared joins take 65,535 visits. One more join exceeds the
      // per-query limit even though every incoming value has the same offset.
      for (unsigned I = 0; I != 16; ++I) {
        MedBlock Block;
        Block.Id = I + 1;
        Block.StartAddr = 0x1010 + 0x10 * I;
        PhiNode Join;
        Join.Output = temp(100 + I, Architecture);
        Join.Args = {{0, Previous}, {int(I + 1), Previous}};
        Previous = Join.Output;
        Block.Phis.push_back(std::move(Join));
        Func.Blocks.push_back(std::move(Block));
        if (I == 14)
          WithinBudget = Previous;
      }
      // This join reaches a previously proved input with some budget left,
      // but one step too little for the input's entire original traversal.
      PhiNode Asymmetric;
      Asymmetric.Output = temp(200, Architecture);
      Asymmetric.Args = {{0, reg(0, Architecture)}, {1, WithinBudget}};
      Func.Blocks.back().Phis.push_back(Asymmetric);
      const std::vector<MedVar> Joins = {
          WithinBudget, Previous, Asymmetric.Output, reg(0, Architecture)};
      const MedVar Over = temp(201, Architecture);
      const MedVar OneOver = temp(202, Architecture);
      Func.Blocks.back().Ops.push_back(unmasked(Over, Previous));
      Func.Blocks.back().Ops.push_back(unmasked(OneOver, Asymmetric.Output));
      std::vector<MedVar> Values = {
          WithinBudget, Over,    OneOver, reg(0, Architecture),
          WithinBudget, OneOver, Over};
      std::vector<std::optional<int64_t>> Expected = {
          0, std::nullopt, std::nullopt, 0, 0, std::nullopt, std::nullopt};
      for (bool Reversed : {false, true}) {
        SCOPED_TRACE(Reversed);
        if (Reversed) {
          std::reverse(Values.begin(), Values.end());
          std::reverse(Expected.begin(), Expected.end());
        }
        EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                  Expected);
        for (size_t I = 0; I < Values.size(); ++I)
          EXPECT_EQ(entryStackOffset(Func, Values[I], Architecture, Format),
                    Expected[I]);
      }
      // An upper bound visits each shared join once, so the values the exact
      // proof leaves to its work limit still have one.
      EXPECT_EQ(entryStackOffsetUpperBounds(Func, Joins, Architecture, Format),
                std::vector<std::optional<int64_t>>(Joins.size(), 0));
    }
  }
}

/// The number of joins one protected scope after another adds to a frame
/// pointer in LongJoinChainsHaveOneDistanceToTheEntryStack.
constexpr unsigned kProtectedScopes = 200;

TEST(MedStackAlignment, LongJoinChainsHaveOneDistanceToTheEntryStack) {
  enum Case {
    Plain,
    // A way into one of the joins has another distance, or none.
    OtherOffset,
    OtherValue,
    NarrowValue,
    // The last join also takes its own value back, unchanged or moved.
    Loop,
    MovingLoop,
    // The runtime, and no edge, gives one of the joins its value.
    ExceptionalEntry,
    TwoDefinitions,
    Cases
  };
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (unsigned Case = 0; Case != Cases; ++Case) {
        SCOPED_TRACE(testing::Message()
                     << static_cast<int>(Architecture) << ":"
                     << static_cast<int>(Format) << ":" << Case);
        const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
        MedFunc Func = frameWithEntrySP(Architecture);
        const MedVar Frame = temp(1, Architecture);
        const MedVar Other = temp(2, Architecture);
        Func.Blocks[0].Ops.push_back(op(NdOp::INT_SUB, Frame,
                                        reg(0, Architecture),
                                        MedVar::makeConst(64, Width)));
        Func.Blocks[0].Ops.push_back(op(NdOp::INT_SUB, Other,
                                        reg(0, Architecture),
                                        MedVar::makeConst(72, Width)));
        MedVar Last = Frame;
        for (unsigned I = 0; I != kProtectedScopes; ++I) {
          // Both the scope's own exit and its handler keep the frame pointer:
          // each join has the one before it twice, once through a copy.
          MedBlock Handler;
          Handler.Id = Func.Blocks.size();
          Handler.StartAddr = Func.Entry + 0x10 * Handler.Id;
          const MedVar Kept = temp(1000 + I, Architecture);
          Handler.Ops.push_back(op(NdOp::COPY, Kept, Last));
          MedBlock After;
          After.Id = Handler.Id + 1;
          After.StartAddr = Handler.StartAddr + 0x10;
          PhiNode Join;
          Join.Output = temp(2000 + I, Architecture);
          Join.Args = {{int(Handler.Id) - 1, Last}, {int(Handler.Id), Kept}};
          if (I == kProtectedScopes / 2) {
            if (Case == OtherOffset)
              Join.Args.back().second = Other;
            if (Case == OtherValue)
              Join.Args.back().second =
                  MedVar::makeUnspecified(Width, Architecture);
            if (Case == NarrowValue)
              Join.Args.back().second.Size /= 2;
            if (Case == ExceptionalEntry)
              Join.ExceptionalEntry = Frame;
            if (Case == TwoDefinitions)
              After.Ops.push_back(op(NdOp::COPY, Join.Output, Frame));
          }
          if (I + 1 == kProtectedScopes &&
              (Case == Loop || Case == MovingLoop)) {
            const MedVar Back = temp(3, Architecture);
            After.Ops.push_back(
                op(NdOp::INT_ADD, Back, Join.Output,
                   MedVar::makeConst(Case == Loop ? 0 : 8, Width)));
            Join.Args.emplace_back(int(After.Id), Back);
          }
          Last = Join.Output;
          After.Phis.push_back(std::move(Join));
          Func.Blocks.push_back(std::move(Handler));
          Func.Blocks.push_back(std::move(After));
        }
        const MedVar Entry = temp(4, Architecture);
        Func.Blocks.back().Ops.push_back(
            op(NdOp::INT_ADD, Entry, Last, MedVar::makeConst(64, Width)));
        const bool Proven = Case == Plain || Case == Loop;
        const std::vector<MedVar> Values{Last, Entry, Frame, Last};
        const std::vector<std::optional<int64_t>> Expected{
            Proven ? std::optional<int64_t>(-64) : std::nullopt,
            Proven ? std::optional<int64_t>(0) : std::nullopt, -64,
            Proven ? std::optional<int64_t>(-64) : std::nullopt};
        EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                  Expected);
        for (size_t I = 0; I < Values.size(); ++I)
          EXPECT_EQ(entryStackOffset(Func, Values[I], Architecture, Format),
                    Expected[I]);
      }
}

TEST(MedStackAlignment, StackQueriesKeepDistinctValueKindsAndVersions) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      MedFunc Func = frameWithEntrySP(Architecture);
      const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
      std::vector<MedVar> Values;
      std::vector<std::optional<int64_t>> Expected;
      for (unsigned I = 0; I != 128; ++I) {
        MedVar Register = reg(I + 1, Architecture);
        MedVar Temporary = temp(Register.Id, Architecture);
        Temporary.SSAVer = Register.SSAVer;
        for (MedVar Value : {Register, Temporary}) {
          const int64_t Offset =
              Value.Kind == MedVar::Reg ? -int64_t(I + 1) : int64_t(I + 1);
          Func.Blocks[0].Ops.push_back(
              op(NdOp::INT_ADD, Value, reg(0, Architecture),
                 MedVar::makeConst(static_cast<uint64_t>(Offset) &
                                       (Width == 4 ? UINT32_MAX : UINT64_MAX),
                                   Width)));
          Values.push_back(Value);
          Expected.push_back(Offset);
        }
      }
      EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                Expected);
      std::reverse(Values.begin(), Values.end());
      std::reverse(Expected.begin(), Expected.end());
      EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                Expected);
    }
  }
}

TEST(MedStackAlignment, ZeroMasksDoNotProveStackAlignment) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (bool Reversed : {false, true}) {
      SCOPED_TRACE(Reversed);
      MedFunc Func = frameWithEntrySP(Architecture);
      auto &Ops = Func.Blocks[0].Ops;
      const uint16_t Width = getTargetRegInfo(Architecture).PointerSize;
      const MedVar Stack = reg(0, Architecture);
      const MedVar Zero =
          MedVar::makeConst(0, Width, ConstantAddressProvenance::Scalar);
      Ops.push_back(op(NdOp::INT_AND, temp(2, Architecture),
                       Reversed ? Zero : Stack, Reversed ? Stack : Zero));
      const MedOp Original = Ops.back();

      simplifyProvenStackAlignment(Func, Architecture, BinaryFormat::MachO);

      // Clearing every bit produces zero, never a stack-relative value.
      // In particular, complement(mask) + 1 must not wrap into an accepted
      // zero alignment for a 64-bit operand.
      EXPECT_EQ(Ops.back().Opcode, NdOp::INT_AND);
      ASSERT_EQ(Ops.back().NumInputs, 2);
      EXPECT_EQ(Ops.back().Inputs[0], Original.Inputs[0]);
      EXPECT_EQ(Ops.back().Inputs[1], Original.Inputs[1]);
    }
  }
}

TEST(MedStackAlignment, ZeroMaskedValuesDoNotBecomeFrameAliases) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (bool Reversed : {false, true}) {
      SCOPED_TRACE(Reversed);
      MedFunc Func = frameWithEntrySP(Architecture);
      auto &Ops = Func.Blocks[0].Ops;
      const uint16_t Width = getTargetRegInfo(Architecture).PointerSize;
      const MedVar Stack = reg(0, Architecture);
      const MedVar Zero =
          MedVar::makeConst(0, Width, ConstantAddressProvenance::Scalar);
      const MedVar Zeroed = temp(2, Architecture);
      const uint64_t Mask =
          Width == 8 ? UINT64_C(0xfffffffffffffff8) : UINT32_C(0xfffffff8);
      const MedVar Alignment =
          MedVar::makeConst(Mask, Width, ConstantAddressProvenance::Scalar);
      Ops.push_back(op(NdOp::INT_AND, Zeroed, Reversed ? Zero : Stack,
                       Reversed ? Stack : Zero));
      Ops.push_back(op(NdOp::INT_AND, temp(3, Architecture),
                       Reversed ? Alignment : Zeroed,
                       Reversed ? Zeroed : Alignment));
      const MedOp Original = Ops.back();

      simplifyProvenStackAlignment(Func, Architecture, BinaryFormat::MachO);

      // A later valid alignment mask does not authenticate its zero-valued
      // input as an entry-stack alias. Neither recursive proof nor rewrites
      // of an earlier definition may introduce that relationship.
      EXPECT_EQ(Ops.back().Opcode, NdOp::INT_AND);
      ASSERT_EQ(Ops.back().NumInputs, 2);
      EXPECT_EQ(Ops.back().Inputs[0], Original.Inputs[0]);
      EXPECT_EQ(Ops.back().Inputs[1], Original.Inputs[1]);
    }
  }
}

TEST(MedStackAlignment, LoopInductionRechecksInteriorQueries) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<int>(Format));
      MedFunc Func = frameWithEntrySP(Architecture);
      const MedVar A = temp(2, Architecture);
      const MedVar B = temp(3, Architecture);
      MedBlock Loop;
      Loop.Id = 1;
      Loop.StartAddr = 0x1010;
      PhiNode Anchored;
      Anchored.Output = A;
      Anchored.Args = {{0, reg(0, Architecture)}, {1, B}};
      Loop.Phis.push_back(std::move(Anchored));
      Loop.Ops.push_back(op(NdOp::COPY, B, A));
      Func.Blocks.push_back(std::move(Loop));
      // A's entry arm anchors an induction proof. Starting at its backedge
      // must recheck B under that assumption, independently of query order.
      EXPECT_EQ(entryStackOffset(Func, A, Architecture, Format), 0);
      EXPECT_EQ(entryStackOffset(Func, B, Architecture, Format), 0);
      std::vector<MedVar> Values{A, B, A, B};
      std::vector<std::optional<int64_t>> Expected{0, 0, 0, 0};
      for (bool Reversed : {false, true}) {
        SCOPED_TRACE(Reversed);
        if (Reversed) {
          std::reverse(Values.begin(), Values.end());
          std::reverse(Expected.begin(), Expected.end());
        }
        EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                  Expected);
      }
      // A conditional backedge value cannot become an independent proof
      // when the complete induction step fails.
      Func.Blocks[1].Ops[0] =
          op(NdOp::INT_ADD, B, A,
             MedVar::makeConst(1, getTargetRegInfo(Architecture).PointerSize));
      for (bool Reversed : {false, true}) {
        if (Reversed)
          std::reverse(Values.begin(), Values.end());
        EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                  std::vector<std::optional<int64_t>>(Values.size()));
      }
    }
  }
}

TEST(MedStackAlignment, BalancedPushGroupsKeepEveryLoopStackCoordinate) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool Drifts : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << static_cast<int>(Architecture) << ":"
                     << static_cast<int>(Format) << ":" << Drifts);
        const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
        auto Func = frameWithEntrySP(Architecture);
        Func.Blocks[0].Ops.push_back(op(NdOp::INT_SUB, reg(1, Architecture),
                                        reg(0, Architecture),
                                        MedVar::makeConst(256, Width)));
        Func.Blocks[0].Succs = {1};
        MedBlock Loop;
        Loop.Id = 1;
        Loop.StartAddr = 0x1010;
        Loop.Preds = {0, 1};
        Loop.Succs = {1};
        MedVar Previous = reg(2, Architecture);
        std::vector<MedVar> Values{Previous};
        std::vector<std::optional<int64_t>> Expected{-256};
        int Version = 3;
        int64_t Offset = -256;
        // The linked x64 fixture calls with four integer stack arguments,
        // one floating argument, then five packed arguments and padding.
        for (int Delta :
             {-8, -8, -8, -8, 32, -8, -8, 16, -8, -8, -8, -8, -8, -8, 48}) {
          const MedVar Next = reg(Version++, Architecture);
          Loop.Ops.push_back(op(NdOp::INT_ADD, Next, Previous,
                                MedVar::makeConst(Delta, Width)));
          Previous = Next;
          Offset += Delta;
          Values.push_back(Next);
          Expected.push_back(Offset);
        }
        PhiNode Join;
        Join.Output = reg(2, Architecture);
        Join.Args = {{0, reg(1, Architecture)}, {1, Previous}};
        Loop.Phis.push_back(std::move(Join));
        if (Drifts) {
          Loop.Ops.back().Inputs[1] = MedVar::makeConst(49, Width);
          Expected.assign(Values.size(), std::nullopt);
        }
        Func.Blocks.push_back(std::move(Loop));
        for (bool Reversed : {false, true}) {
          if (Reversed) {
            std::reverse(Values.begin(), Values.end());
            std::reverse(Expected.begin(), Expected.end());
          }
          EXPECT_EQ(entryStackOffsets(Func, Values, Architecture, Format),
                    Expected);
          for (size_t I = 0; I < Values.size(); ++I)
            EXPECT_EQ(entryStackOffset(Func, Values[I], Architecture, Format),
                      Expected[I]);
        }
      }
}

} // namespace

#include "MedScalarSelectRangeTests.inc"

namespace {
/// `Output = Input & -Alignment`.
MedOp alignedDown(MedVar Output, MedVar Input, uint64_t Alignment) {
  const uint64_t Mask = Output.Size == 4 ? uint32_t(0) - uint32_t(Alignment)
                                         : uint64_t(0) - Alignment;
  return op(
      NdOp::INT_AND, Output, Input,
      MedVar::makeConst(Mask, Output.Size, ConstantAddressProvenance::Scalar));
}

/// The bounds of \p Value from the entry stack pointer: at \p Offset from a
/// stack pointer aligned to 64, which takes up to 63 bytes off the entry's.
void expectRealigned(const MedFunc &Func, MedVar Value, Arch Architecture,
                     int64_t Offset) {
  const auto Range =
      entryStackOffsetRanges(Func, {Value}, Architecture, BinaryFormat::ELF)
          .front();
  ASSERT_TRUE(Range);
  EXPECT_EQ(Range->Min, Offset - 63);
  EXPECT_EQ(Range->Max, Offset);
  EXPECT_EQ(entryStackOffsetUpperBounds(Func, {Value}, Architecture,
                                        BinaryFormat::ELF)
                .front(),
            Offset);
  EXPECT_FALSE(entryStackOffset(Func, Value, Architecture, BinaryFormat::ELF));
}

TEST(MedStackAlignment, ARealignedFrameKeepsItsBoundsPastAnyNumberOfCalls) {
  // `and sp, -64`, then more pushes and pops than a nested proof follows, one
  // of them through the wide copy an i386 address takes.
  constexpr unsigned Calls =
      2 * limits::ir::kMedStackAlignmentResolveDepthLimit;
  for (Arch A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    const uint16_t Width = getTargetRegInfo(A).PointerSize;
    auto Func = frameWithEntrySP(A);
    auto &Ops = Func.Blocks[0].Ops;
    Ops.push_back(alignedDown(reg(1, A), reg(0, A), 64));
    MedVar Top = reg(1, A);
    if (Width == 4) {
      MedVar Wide = temp(1, A);
      Wide.Size = 8;
      Ops.push_back(op(NdOp::INT_ZEXT, Wide, Top));
      Top = temp(2, A);
      Ops.push_back(op(NdOp::SUBBYTES, Top, Wide, MedVar::makeConst(0, 4)));
    }
    for (unsigned I = 0; I < Calls; ++I) {
      const MedVar Pushed = reg(2 + 2 * I, A), Popped = reg(3 + 2 * I, A);
      Ops.push_back(
          op(NdOp::INT_SUB, Pushed, Top, MedVar::makeConst(Width, Width)));
      Ops.push_back(
          op(NdOp::INT_ADD, Popped, Pushed, MedVar::makeConst(Width, Width)));
      Top = Popped;
    }
    const MedVar Local = temp(3, A);
    Ops.push_back(op(NdOp::INT_SUB, Local, Top, MedVar::makeConst(16, Width)));
    expectRealigned(Func, Top, A, 0);
    expectRealigned(Func, Local, A, -16);
  }
}

TEST(MedStackAlignment, ALoopOfBalancedCallsKeepsARealignedFrame) {
  // for (;;) { if (c) { push; call; pop; } } below a realigned frame. A pop
  // too many on one arm raises the stack on each turn, and nothing is bounded.
  for (Arch A : {Arch::X86, Arch::X64})
    for (const bool Unbalanced : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(Unbalanced);
      const uint16_t Width = getTargetRegInfo(A).PointerSize;
      auto Func = frameWithEntrySP(A);
      const MedVar Head = reg(3, A), Tail = reg(6, A);
      Func.Blocks[0].Ops.push_back(alignedDown(reg(1, A), reg(0, A), 64));
      Func.Blocks[0].Ops.push_back(op(NdOp::INT_SUB, reg(2, A), reg(1, A),
                                      MedVar::makeConst(32, Width)));
      Func.Blocks[0].Succs = {1};
      const auto Block = [&](int Id, std::vector<int> Preds,
                             std::vector<int> Succs) {
        MedBlock B;
        B.Id = Id;
        B.StartAddr = 0x1000 + 0x10 * Id;
        B.Preds.assign(Preds.begin(), Preds.end());
        B.Succs.assign(Succs.begin(), Succs.end());
        return B;
      };
      MedBlock Loop = Block(1, {0, 3}, {2, 3}), Arm = Block(2, {1}, {3}),
               Latch = Block(3, {1, 2}, {1});
      PhiNode Join;
      Join.Output = Head;
      Join.Args = {{0, reg(2, A)}, {3, Tail}};
      Loop.Phis.push_back(Join);
      Arm.Ops.push_back(
          op(NdOp::INT_SUB, reg(4, A), Head, MedVar::makeConst(Width, Width)));
      Arm.Ops.push_back(
          op(NdOp::INT_ADD, reg(5, A), reg(4, A),
             MedVar::makeConst(Unbalanced ? 2 * Width : Width, Width)));
      Join.Output = Tail;
      Join.Args = {{1, Head}, {2, reg(5, A)}};
      Latch.Phis.push_back(Join);
      for (MedBlock *B : {&Loop, &Arm, &Latch})
        Func.Blocks.push_back(std::move(*B));
      if (!Unbalanced) {
        expectRealigned(Func, Head, A, -32);
        expectRealigned(Func, reg(4, A), A, -32 - Width);
        expectRealigned(Func, Tail, A, -32);
        continue;
      }
      EXPECT_FALSE(
          entryStackOffsetRanges(Func, {Head}, A, BinaryFormat::ELF).front());
      EXPECT_FALSE(
          entryStackOffsetUpperBounds(Func, {Head}, A, BinaryFormat::ELF)
              .front());
    }
}

TEST(MedStackAlignment, ArmsThatEndAtDifferentDepthsKeepTheHigherBound) {
  // One arm leaves a pushed argument on a realigned stack. The join has no
  // one offset from it, and each side still is no higher than the frame.
  for (Arch A : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<unsigned>(A));
    const uint16_t Width = getTargetRegInfo(A).PointerSize;
    auto Func = frameWithEntrySP(A);
    Func.Blocks[0].Ops.push_back(alignedDown(reg(1, A), reg(0, A), 64));
    Func.Blocks[0].Ops.push_back(
        op(NdOp::INT_SUB, reg(2, A), reg(1, A), MedVar::makeConst(32, Width)));
    MedBlock Arm, Join;
    Arm.Id = 1;
    Arm.Preds = {0};
    Arm.Succs = {2};
    Arm.Ops.push_back(op(NdOp::INT_SUB, reg(3, A), reg(2, A),
                         MedVar::makeConst(Width, Width)));
    Join.Id = 2;
    Join.Preds = {0, 1};
    PhiNode Phi;
    Phi.Output = reg(4, A);
    Phi.Args = {{0, reg(2, A)}, {1, reg(3, A)}};
    Join.Phis.push_back(Phi);
    Func.Blocks[0].Succs = {1, 2};
    Func.Blocks.push_back(std::move(Arm));
    Func.Blocks.push_back(std::move(Join));
    const auto Range =
        entryStackOffsetRanges(Func, {reg(4, A)}, A, BinaryFormat::ELF).front();
    ASSERT_TRUE(Range);
    EXPECT_EQ(Range->Min, -32 - Width - 63);
    EXPECT_EQ(Range->Max, -32);
    EXPECT_EQ(
        entryStackOffsetUpperBounds(Func, {reg(4, A)}, A, BinaryFormat::ELF)
            .front(),
        -32);
  }
}

TEST(MedStackAlignment, AMaskTheEntrySettlesIsExactInALoop) {
  // An x86-64 function enters at 8 modulo 16, so `sub rsp, 24` leaves the
  // stack aligned and an `and rsp, -16` in a loop changes nothing. The same
  // mask after `sub rsp, 32` takes 8 bytes off on the first turn alone, and
  // the loop holds no one offset.
  for (const int64_t Frame : {24, 32}) {
    SCOPED_TRACE(Frame);
    const Arch A = Arch::X64;
    auto Func = frameWithEntrySP(A);
    const MedVar Head = reg(2, A), Aligned = reg(3, A), Back = reg(5, A);
    Func.Blocks[0].Ops.push_back(
        op(NdOp::INT_SUB, reg(1, A), reg(0, A), MedVar::makeConst(Frame, 8)));
    Func.Blocks[0].Succs = {1};
    MedBlock Loop;
    Loop.Id = 1;
    Loop.StartAddr = 0x1010;
    Loop.Preds = {0, 1};
    Loop.Succs = {1};
    PhiNode Join;
    Join.Output = Head;
    Join.Args = {{0, reg(1, A)}, {1, Back}};
    Loop.Phis.push_back(Join);
    Loop.Ops.push_back(alignedDown(Aligned, Head, 16));
    Loop.Ops.push_back(
        op(NdOp::INT_SUB, reg(4, A), Aligned, MedVar::makeConst(16, 8)));
    Loop.Ops.push_back(
        op(NdOp::INT_ADD, Back, reg(4, A), MedVar::makeConst(16, 8)));
    Func.Blocks.push_back(std::move(Loop));
    const std::optional<int64_t> Expected =
        Frame == 24 ? std::optional<int64_t>(-24) : std::nullopt;
    EXPECT_EQ(entryStackOffset(Func, Head, A, BinaryFormat::ELF), Expected);
    EXPECT_EQ(entryStackOffset(Func, Aligned, A, BinaryFormat::ELF), Expected);
    // Neither way in raises it.
    EXPECT_EQ(
        entryStackOffsetUpperBounds(Func, {Head}, A, BinaryFormat::ELF).front(),
        -Frame);
  }
}

TEST(MedStackAlignment, RepeatedEntryQueriesKeepTheirActualValues) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    auto F = frameWithEntrySP(A);
    const auto Base = temp(101, A);
    F.Blocks.front().Ops.push_back(
        op(NdOp::INT_SUB, Base, reg(0, A), MedVar::makeConst(32, Base.Size)));
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (unsigned I = 0; I != 64; ++I) {
        EXPECT_EQ(entryStackOffset(F, Base, A, Format), -32);
        EXPECT_FALSE(entryStackOffset(F, temp(102, A), A, Format));
      }
  }
}
} // namespace

namespace {
TEST(MedStackAlignment, ReusableOffsetsInvalidateChangedDefinitionsAndJoins) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    MedFunc Func = frameWithEntrySP(A);
    const MedVar Base = temp(10, A);
    const MedVar Joined = temp(11, A);
    Func.Blocks.front().Ops.push_back(
        op(NdOp::INT_SUB, Base, reg(0, A), MedVar::makeConst(32, Base.Size)));
    MedBlock Merge;
    Merge.Id = 1;
    Merge.Preds = {0};
    Merge.Phis.push_back({Joined, {{0, Base}}});
    Func.Blocks.front().Succs = {1};
    Func.Blocks.push_back(std::move(Merge));
    MedEntryStackOffsets Offsets(Func, A, BinaryFormat::ELF);
    for (MedVar V : {Base, Joined, reg(0, A), Joined, Base})
      EXPECT_EQ(Offsets.query(V), V == reg(0, A) ? 0 : -32);

    Func.Blocks.front().Ops.back().Inputs[1] = MedVar::makeConst(48, Base.Size);
    Offsets.invalidate();
    EXPECT_EQ(Offsets.query(Joined), -48);
    EXPECT_EQ(Offsets.query(Base), -48);

    // Appending can relocate PHI storage. A new incoming path also changes
    // the answer of an already queried value.
    Func.Blocks.back().Preds.push_back(1);
    Func.Blocks.back().Succs = {1};
    Func.Blocks.back().Phis.front().Args.emplace_back(1, reg(0, A));
    Func.Blocks.back().Phis.push_back({temp(12, A), {{0, Base}, {1, Base}}});
    Offsets.invalidate();
    EXPECT_FALSE(Offsets.query(Joined));
    EXPECT_EQ(Offsets.query(Base), -48);
    EXPECT_EQ(Offsets.query(temp(12, A)), -48);

    // A second definition must invalidate a previously proven offset too.
    Func.Blocks.back().Ops.push_back(op(NdOp::COPY, Base, reg(0, A)));
    Offsets.invalidate();
    EXPECT_FALSE(Offsets.query(Base));
    EXPECT_FALSE(Offsets.query(temp(12, A)));
  }
}
} // namespace

namespace {
/// What a batch answers and what a separate proof of each value answers.
void expectBatchAnswersAsSeparateProofs(const MedFunc &Func,
                                        std::vector<MedVar> Values,
                                        Arch Architecture,
                                        BinaryFormat Format) {
  for (bool Reversed : {false, true}) {
    SCOPED_TRACE(Reversed);
    if (Reversed)
      std::reverse(Values.begin(), Values.end());
    const auto Batch = entryStackOffsets(Func, Values, Architecture, Format);
    ASSERT_EQ(Batch.size(), Values.size());
    for (size_t I = 0; I < Values.size(); ++I) {
      SCOPED_TRACE(I);
      EXPECT_EQ(Batch[I],
                entryStackOffset(Func, Values[I], Architecture, Format));
    }
  }
}

TEST(MedStackAlignment, AFailedJoinAnswersOnlyAStartWithNoMoreSteps) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
    MedFunc Func = frameWithEntrySP(Architecture);
    // Fifteen shared joins take 65,535 visits, one short of a query's limit.
    MedVar Join = reg(0, Architecture);
    for (unsigned I = 0; I != 15; ++I) {
      MedBlock Block;
      Block.Id = I + 1;
      Block.StartAddr = 0x1010 + 0x10 * I;
      PhiNode Shared;
      Shared.Output = temp(100 + I, Architecture);
      Shared.Args = {{0, Join}, {int(I + 1), Join}};
      Join = Shared.Output;
      Block.Phis.push_back(std::move(Shared));
      Func.Blocks.push_back(std::move(Block));
    }
    // One displacement above the join leaves its proof every step it needs;
    // one more operation leaves one too few.
    const MedVar Near = temp(300, Architecture);
    const MedVar Far = temp(301, Architecture);
    auto &Ops = Func.Blocks.back().Ops;
    Ops.push_back(op(NdOp::INT_ADD, Near, Join, MedVar::makeConst(8, Width)));
    Ops.push_back(unmasked(Far, Near));
    const BinaryFormat Format = BinaryFormat::ELF;
    EXPECT_EQ(entryStackOffset(Func, Join, Architecture, Format), 0);
    EXPECT_EQ(entryStackOffset(Func, Near, Architecture, Format), 8);
    EXPECT_EQ(entryStackOffset(Func, Far, Architecture, Format), std::nullopt);
    // The failure of the far query answers itself again, and neither the
    // join nor the query that reaches it one step earlier.
    for (const std::vector<MedVar> &Values :
         {std::vector<MedVar>{Far, Near, Join, Far, Near},
          std::vector<MedVar>{Far, Far, Join, Near},
          std::vector<MedVar>{Join, Far, Near, Far}})
      expectBatchAnswersAsSeparateProofs(Func, Values, Architecture, Format);
    EXPECT_EQ(
        entryStackOffsets(Func, {Far, Near, Join, Far}, Architecture, Format),
        (std::vector<std::optional<int64_t>>{std::nullopt, 8, 0,
                                             std::nullopt}));
  }
}

/// Puts an address below the entry's stack pointer in \p Output and returns
/// its offset from it. With \p SetsBit the address sets a bit that the ABI's
/// alignment leaves clear, which only the nested proof of a query follows, and
/// not the one that solves joins together.
int64_t lowerFrame(MedFunc &Func, const MedVar &Output, bool SetsBit) {
  const Arch Architecture = Output.TheArch;
  const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
  const MedVar Lowered = SetsBit ? temp(1, Architecture) : Output;
  auto &Ops = Func.Blocks[0].Ops;
  Ops.push_back(op(NdOp::INT_SUB, Lowered, reg(0, Architecture),
                   MedVar::makeConst(64, Width)));
  if (SetsBit)
    Ops.push_back(
        op(NdOp::INT_OR, Output, Lowered, MedVar::makeConst(1, Width)));
  return SetsBit ? -63 : -64;
}

TEST(MedStackAlignment, AFailedJoinAnswersOnlyUnderTheDefinitionsItMet) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (bool SetsBit : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << static_cast<int>(Architecture) << ":"
                     << static_cast<int>(Format) << ":" << SetsBit);
        const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
        MedFunc Func = frameWithEntrySP(Architecture);
        const MedVar Initial = temp(2, Architecture);
        const MedVar Outer = temp(3, Architecture);
        const MedVar Inner = temp(4, Architecture);
        const MedVar Around = temp(5, Architecture);
        const MedVar Aside = temp(6, Architecture);
        const MedVar Above = temp(7, Architecture);
        const int64_t Base = lowerFrame(Func, Initial, SetsBit);
        // The inner join takes both its ways from a copy of the outer one, so
        // only the two joins together prove the outer join's offset, through
        // that copy.
        MedBlock Loop;
        Loop.Id = 1;
        Loop.StartAddr = 0x1010;
        Loop.Phis = {{Outer, {{0, Initial}, {1, Inner}}},
                     {Inner, {{1, Around}, {2, Around}}}};
        Loop.Ops.push_back(op(NdOp::COPY, Around, Outer));
        Loop.Ops.push_back(op(NdOp::COPY, Aside, Outer));
        Loop.Ops.push_back(
            op(NdOp::INT_ADD, Above, Around, MedVar::makeConst(16, Width)));
        Func.Blocks.push_back(std::move(Loop));
        // The nested proof of a query that starts at the copy keeps it
        // active, and the joins' proof refuses an active copy; that of one
        // that starts beside it does not. Where the joins can be solved
        // together, the answer does not depend on where the query starts.
        const auto FromTheCopy = [&](int64_t Offset) {
          return SetsBit ? std::nullopt : std::optional(Offset);
        };
        EXPECT_EQ(entryStackOffset(Func, Outer, Architecture, Format), Base);
        EXPECT_EQ(entryStackOffset(Func, Inner, Architecture, Format), Base);
        EXPECT_EQ(entryStackOffset(Func, Aside, Architecture, Format), Base);
        EXPECT_EQ(entryStackOffset(Func, Around, Architecture, Format),
                  FromTheCopy(Base));
        EXPECT_EQ(entryStackOffset(Func, Above, Architecture, Format),
                  FromTheCopy(Base + 16));
        for (const std::vector<MedVar> &Values :
             {std::vector<MedVar>{Around, Outer, Aside, Above, Around, Inner},
              std::vector<MedVar>{Above, Aside, Around, Outer},
              std::vector<MedVar>{Aside, Around, Inner, Above, Outer}})
          expectBatchAnswersAsSeparateProofs(Func, Values, Architecture,
                                             Format);
        EXPECT_EQ(entryStackOffsets(Func, {Around, Outer, Aside, Above, Around},
                                    Architecture, Format),
                  (std::vector<std::optional<int64_t>>{
                      FromTheCopy(Base), Base, Base, FromTheCopy(Base + 16),
                      FromTheCopy(Base)}));
      }
}

TEST(MedStackAlignment, AFailedJoinAnswersOnlyAtItsOwnDepth) {
  const Arch Architecture = Arch::X64;
  const BinaryFormat Format = BinaryFormat::ELF;
  MedFunc Func = frameWithEntrySP(Architecture);
  const MedVar Initial = temp(2, Architecture);
  const int64_t Base = lowerFrame(Func, Initial, /*SetsBit=*/true);
  // Each join nests its ways one level, and the address they start from takes
  // one more: this many joins prove from a query of their own and from no
  // deeper start.
  MedBlock Nest;
  Nest.Id = 1;
  Nest.StartAddr = 0x1010;
  MedVar Deep = Initial;
  for (int I = 1; I != limits::ir::kMedStackAlignmentResolveDepthLimit; ++I) {
    PhiNode Next;
    Next.Output = temp(100 + I, Architecture);
    Next.Args = {{0, Deep}, {1, Initial}};
    Nest.Phis.push_back(Next);
    Deep = Next.Output;
  }
  // An operation that sets a bit proves its operand a level down; a
  // displacement stays at its own level.
  const MedVar Set = temp(300, Architecture);
  const MedVar Moved = temp(301, Architecture);
  Nest.Ops.push_back(op(NdOp::INT_OR, Set, Deep, MedVar::makeConst(1, 8)));
  Nest.Ops.push_back(op(NdOp::INT_ADD, Moved, Deep, MedVar::makeConst(16, 8)));
  Func.Blocks.push_back(std::move(Nest));
  EXPECT_EQ(entryStackOffset(Func, Deep, Architecture, Format), Base);
  EXPECT_EQ(entryStackOffset(Func, Moved, Architecture, Format), Base + 16);
  EXPECT_EQ(entryStackOffset(Func, Set, Architecture, Format), std::nullopt);
  for (const std::vector<MedVar> &Values :
       {std::vector<MedVar>{Set, Deep, Moved, Set},
        std::vector<MedVar>{Set, Set, Moved, Deep},
        std::vector<MedVar>{Moved, Set, Deep}})
    expectBatchAnswersAsSeparateProofs(Func, Values, Architecture, Format);
  EXPECT_EQ(
      entryStackOffsets(Func, {Set, Deep, Moved, Set}, Architecture, Format),
      (std::vector<std::optional<int64_t>>{std::nullopt, Base, Base + 16,
                                           std::nullopt}));
}

TEST(MedStackAlignment, BatchedQueriesAnswerAsSeparateProofsOfGeneratedGraphs) {
  // Joins, copies, displacements, masks and values with no stack origin, wired
  // at random: loops that hold their offset and loops that drift, shared and
  // nested joins up to both limits of a query.
  for (Arch Architecture : {Arch::X64, Arch::ARM})
    for (uint64_t Seed = 0; Seed != 300; ++Seed) {
      SCOPED_TRACE(testing::Message()
                   << static_cast<int>(Architecture) << ":" << Seed);
      uint64_t State = (Seed + 1) * 0x9E3779B97F4A7C15ull;
      const auto Pick = [&](unsigned Bound) {
        State ^= State << 13;
        State ^= State >> 7;
        State ^= State << 17;
        return static_cast<unsigned>(State % Bound);
      };
      const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
      MedFunc Func = frameWithEntrySP(Architecture);
      std::vector<MedVar> Values{reg(0, Architecture)};
      const unsigned Count = 4 + Pick(10);
      for (unsigned I = 0; I != Count; ++I) {
        Values.push_back(temp(10 + I, Architecture));
        // A 32-bit target also carries an address in a 64-bit container.
        if (Width == 4 && Pick(6) == 0)
          Values.back().Size = 8;
      }
      // Some graphs get a run of shared joins (work) or of nested joins
      // (depth) that ends near a query's limit.
      const unsigned Run = Pick(8);
      if (Run < 2) {
        const unsigned Length =
            Run == 0
                ? 13 + Pick(4)
                : limits::ir::kMedStackAlignmentResolveDepthLimit - 2 + Pick(4);
        MedVar Previous = Values[Pick(Values.size())];
        for (unsigned I = 0; I != Length; ++I) {
          MedBlock Block;
          Block.Id = Func.Blocks.size();
          Block.StartAddr = 0x1000 + 16 * Block.Id;
          PhiNode Join;
          Join.Output = temp(200 + I, Architecture);
          Join.Args = {{0, Previous},
                       {1, Run == 0 ? Previous : reg(0, Architecture)}};
          Previous = Join.Output;
          Block.Phis.push_back(std::move(Join));
          Func.Blocks.push_back(std::move(Block));
        }
        Values.push_back(Previous);
      }
      const auto Any = [&] { return Values[Pick(Values.size())]; };
      for (unsigned I = 0; I != Count; ++I) {
        const MedVar Output = Values[1 + I];
        MedBlock Block;
        Block.Id = Func.Blocks.size();
        Block.StartAddr = 0x1000 + 16 * Block.Id;
        if (Output.Size != Width) {
          MedVar Narrow = Any();
          while (Narrow.Size != Width)
            Narrow = Any();
          Block.Ops.push_back(op(NdOp::INT_ZEXT, Output, Narrow));
          Func.Blocks.push_back(std::move(Block));
          continue;
        }
        switch (Pick(10)) {
        case 0:
        case 1:
        case 2:
        case 3: {
          PhiNode Join;
          Join.Output = Output;
          const unsigned Ways = 1 + Pick(3);
          for (unsigned Way = 0; Way != Ways; ++Way)
            Join.Args.emplace_back(Way, Any());
          Block.Phis.push_back(std::move(Join));
          break;
        }
        case 4:
        case 5:
          Block.Ops.push_back(op(NdOp::COPY, Output, Any()));
          break;
        case 6:
          Block.Ops.push_back(op(NdOp::INT_ADD, Output, Any(),
                                 MedVar::makeConst(8 * Pick(3), Width)));
          break;
        case 7:
          Block.Ops.push_back(op(NdOp::INT_SUB, Output, Any(),
                                 MedVar::makeConst(8 * Pick(3), Width)));
          break;
        case 8:
          Block.Ops.push_back(
              op(NdOp::INT_AND, Output, Any(),
                 MedVar::makeConst(
                     Width == 8 ? ~uint64_t{3} : uint64_t{0xfffffffc}, Width)));
          break;
        default:
          Block.Ops.push_back(
              op(NdOp::INT_MULT, Output, Any(), MedVar::makeConst(3, Width)));
          break;
        }
        Func.Blocks.push_back(std::move(Block));
      }
      std::vector<MedVar> Queries = Values;
      for (unsigned I = 0; I != Count; ++I)
        Queries.push_back(Any());
      for (size_t I = Queries.size(); I > 1; --I)
        std::swap(Queries[I - 1], Queries[Pick(I)]);
      expectBatchAnswersAsSeparateProofs(Func, Queries, Architecture,
                                         BinaryFormat::ELF);
    }
}
} // namespace
namespace {
TEST(MedStackAlignment,
     AFailedJoinAnswersOnlyUnderTheDefinitionsItsJoinWalkMet) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::X86, Arch::ARM})
    for (bool SetsBit : {false, true}) {
      SCOPED_TRACE(testing::Message()
                   << static_cast<int>(Architecture) << ":" << SetsBit);
      const BinaryFormat Format = BinaryFormat::ELF;
      MedFunc Func = frameWithEntrySP(Architecture);
      const MedVar Initial = temp(2, Architecture);
      const MedVar Outer = temp(3, Architecture);
      const MedVar Early = temp(4, Architecture);
      const MedVar Late = temp(5, Architecture);
      const MedVar Around = temp(6, Architecture);
      const MedVar Aside = temp(7, Architecture);
      const int64_t Base = lowerFrame(Func, Initial, SetsBit);
      // The early join fails the outer join's own proof before it reaches the
      // late one, so only the walk over the joins together reaches the copy
      // the late join takes.
      MedBlock Loop;
      Loop.Id = 1;
      Loop.StartAddr = 0x1010;
      Loop.Phis = {{Outer, {{0, Initial}, {1, Early}, {2, Late}}},
                   {Early, {{1, Outer}, {2, Outer}}},
                   {Late, {{1, Around}}}};
      Loop.Ops.push_back(op(NdOp::COPY, Around, Outer));
      Loop.Ops.push_back(op(NdOp::COPY, Aside, Outer));
      Func.Blocks.push_back(std::move(Loop));
      EXPECT_EQ(entryStackOffset(Func, Outer, Architecture, Format), Base);
      EXPECT_EQ(entryStackOffset(Func, Aside, Architecture, Format), Base);
      const std::optional<int64_t> FromTheCopy =
          SetsBit ? std::nullopt : std::optional(Base);
      EXPECT_EQ(entryStackOffset(Func, Around, Architecture, Format),
                FromTheCopy);
      for (const std::vector<MedVar> &Values :
           {std::vector<MedVar>{Around, Outer, Aside, Around},
            std::vector<MedVar>{Aside, Around, Outer, Late, Early}})
        expectBatchAnswersAsSeparateProofs(Func, Values, Architecture, Format);
      EXPECT_EQ(entryStackOffsets(Func, {Around, Outer, Aside, Around},
                                  Architecture, Format),
                (std::vector<std::optional<int64_t>>{FromTheCopy, Base, Base,
                                                     FromTheCopy}));
    }
}

TEST(MedStackAlignment, AFailedJoinAnswersOnlyUnderTheWideAddressItRefused) {
  for (Arch Architecture : {Arch::X86, Arch::ARM}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const BinaryFormat Format = BinaryFormat::ELF;
    MedFunc Func = frameWithEntrySP(Architecture);
    const MedVar Initial = temp(2, Architecture);
    const MedVar Outer = temp(3, Architecture);
    const MedVar Inner = temp(4, Architecture);
    MedVar Wide = temp(5, Architecture);
    MedVar Aside = temp(6, Architecture);
    Wide.Size = Aside.Size = 8;
    Func.Blocks[0].Ops.push_back(op(NdOp::INT_SUB, Initial,
                                    reg(0, Architecture),
                                    MedVar::makeConst(64, 4)));
    // The inner join takes the outer one through its address container. A
    // query that starts at that container keeps it active, and a proof
    // refuses an active container; one that starts at another container of
    // the same join reaches the join at the same depth and proves it.
    MedBlock Loop;
    Loop.Id = 1;
    Loop.StartAddr = 0x1010;
    Loop.Phis = {{Outer, {{0, Initial}, {1, Inner}}},
                 {Inner, {{1, Wide}, {2, Initial}}}};
    Loop.Ops.push_back(op(NdOp::INT_ZEXT, Wide, Outer));
    Loop.Ops.push_back(op(NdOp::INT_ZEXT, Aside, Outer));
    Func.Blocks.push_back(std::move(Loop));
    const std::optional<int64_t> None;
    EXPECT_EQ(entryStackOffset(Func, Outer, Architecture, Format), -64);
    EXPECT_EQ(entryStackOffset(Func, Inner, Architecture, Format), -64);
    EXPECT_EQ(entryStackOffset(Func, Aside, Architecture, Format), -64);
    EXPECT_EQ(entryStackOffset(Func, Wide, Architecture, Format), None);
    for (const std::vector<MedVar> &Values :
         {std::vector<MedVar>{Wide, Aside, Outer, Inner, Wide},
          std::vector<MedVar>{Inner, Wide, Outer, Aside}})
      expectBatchAnswersAsSeparateProofs(Func, Values, Architecture, Format);
    EXPECT_EQ(entryStackOffsets(Func, {Wide, Aside, Outer, Inner, Wide},
                                Architecture, Format),
              (std::vector<std::optional<int64_t>>{None, -64, -64, -64, None}));
  }
}

// --- How a function is entered ---

/// A function whose x64 unwind record begins with a machine frame, with or
/// without the error code the processor pushes for some exceptions, then a
/// push of rbp.
MedFunc belowAMachineFrame(bool ErrorCode) {
  MedFunc Func;
  Func.Entry = 0x140001000;
  ExceptionFunction EH;
  EH.CodeRange = {Func.Entry, Func.Entry + 0x40};
  EH.Encoding = ExceptionEncoding::X64UnwindV2;
  EH.PrologueSize = 1;
  UnwindOperation Push;
  Push.Kind = UnwindOperationKind::PushNonVolatile;
  Push.CodeOffset = 1;
  Push.Register = 5;
  UnwindOperation Machine;
  Machine.Kind = UnwindOperationKind::PushMachineFrame;
  Machine.OpInfo = ErrorCode;
  EH.UnwindOperations = {Push, Machine};
  Func.ExceptionMetadata = std::move(EH);
  return Func;
}

TEST(FunctionEntryKind, AnExceptionWithAnErrorCodeEntersOnAnAlignedStack) {
  // The processor aligns the stack and pushes five words, and for a page
  // fault a sixth: the handler starts 16-byte aligned, on the error code.
  const MedFunc Fault = belowAMachineFrame(/*ErrorCode=*/true);
  EXPECT_EQ(functionEntryKind(Fault, StackEntryKind::Call),
            StackEntryKind::ProcessEntry);
  EXPECT_EQ(syntheticEntryStackResidue(
                Arch::X64, BinaryFormat::COFF,
                functionEntryKind(Fault, StackEntryKind::Call)),
            0u);
  // Without the code, the interrupted address stands where a call's return
  // address would: the residue of a call.
  const MedFunc Interrupt = belowAMachineFrame(/*ErrorCode=*/false);
  EXPECT_EQ(functionEntryKind(Interrupt, StackEntryKind::Call),
            StackEntryKind::Call);
  EXPECT_EQ(syntheticEntryStackResidue(Arch::X64, BinaryFormat::COFF,
                                       StackEntryKind::Call),
            8u);
}

TEST(FunctionEntryKind, OnlyTheFunctionsOwnRecordSaysHowItIsEntered) {
  // A part laid out apart carries the record of the function it belongs to,
  // and is entered by a jump with whatever stack that function has by then.
  MedFunc Part = belowAMachineFrame(/*ErrorCode=*/true);
  Part.Entry += 0x20;
  EXPECT_EQ(functionEntryKind(Part, StackEntryKind::Call),
            StackEntryKind::Call);
  // A machine frame is the first thing on the stack or none of this entry's.
  MedFunc Later = belowAMachineFrame(/*ErrorCode=*/true);
  Later.ExceptionMetadata->UnwindOperations.back().CodeOffset = 1;
  EXPECT_EQ(functionEntryKind(Later, StackEntryKind::Call),
            StackEntryKind::Call);
  // A stub that pushed more before it jumped here left the stack elsewhere.
  MedFunc Stub = belowAMachineFrame(/*ErrorCode=*/true);
  Stub.ExceptionMetadata->UnwindOperations.front().CodeOffset = 0;
  EXPECT_EQ(functionEntryKind(Stub, StackEntryKind::Call),
            StackEntryKind::Call);
  // Another table's codes are not x64 unwind codes.
  MedFunc Other = belowAMachineFrame(/*ErrorCode=*/true);
  Other.ExceptionMetadata->Encoding = ExceptionEncoding::ARM64Unpacked;
  EXPECT_EQ(functionEntryKind(Other, StackEntryKind::Call),
            StackEntryKind::Call);
}

TEST(FunctionEntryKind, AlignedAccessesToTheEntryStackRefuteACall) {
  // `movaps xmm0, [rsp+1a0h]` faults unless RSP is 16-byte aligned, and a call
  // leaves it eight bytes off: code that reads the record it is entered on
  // that way was jumped to with the stack pointer at the record.
  constexpr Arch X64 = Arch::X64;
  const auto Guarded = [&](std::initializer_list<int64_t> Offsets,
                           uint64_t Alignment = 16) {
    MedFunc Func = frameWithEntrySP(X64);
    int Id = 2;
    for (const int64_t Offset : Offsets) {
      Func.Blocks[0].Ops.push_back(op(NdOp::INT_ADD, temp(Id, X64), reg(0, X64),
                                      MedVar::makeConst(uint64_t(Offset), 8)));
      MedOp Guard;
      Guard.Opcode = NdOp::INTRINSIC;
      Guard.addInput(MedVar::makeConst(uint64_t(Intrinsic::RequireAligned), 2));
      Guard.addInput(temp(Id++, X64));
      Guard.addInput(MedVar::makeConst(Alignment, 8));
      Func.Blocks[0].Ops.push_back(Guard);
    }
    return Func;
  };
  const auto Kind = [&](const MedFunc &Func, Arch Architecture = Arch::X64) {
    return functionEntryKind(Func, StackEntryKind::Call, Architecture,
                             BinaryFormat::COFF);
  };
  EXPECT_EQ(Kind(Guarded({0x1a0})), StackEntryKind::ProcessEntry);
  EXPECT_EQ(Kind(Guarded({0x1a0, -0x20, 0x60})), StackEntryKind::ProcessEntry);
  // A called function's aligned accesses lie eight bytes off the others.
  EXPECT_EQ(Kind(Guarded({-0x28})), StackEntryKind::Call);
  // One of each kind says nothing: some way in faults either way.
  EXPECT_EQ(Kind(Guarded({0x1a0, -0x28})), StackEntryKind::Call);
  // Eight-byte alignment holds behind a call too.
  EXPECT_EQ(Kind(Guarded({0x1a0}, 8)), StackEntryKind::Call);
  // An address nothing places tells neither way.
  MedFunc Loaded = Guarded({0x1a0});
  Loaded.Blocks[0].Ops[1] = op(NdOp::LOAD, temp(2, X64), reg(0, X64));
  EXPECT_EQ(Kind(Loaded), StackEntryKind::Call);
  MedFunc Both = Guarded({0x1a0, 0x1b0});
  Both.Blocks[0].Ops[1] = op(NdOp::LOAD, temp(2, X64), reg(0, X64));
  EXPECT_EQ(Kind(Both), StackEntryKind::ProcessEntry);
  // Nor does a check that never runs, or one whose target is not named.
  MedFunc Dead = Guarded({0x1a0});
  Dead.Blocks[0].Ops.back().Dead = true;
  EXPECT_EQ(Kind(Dead), StackEntryKind::Call);
  EXPECT_EQ(Kind(Guarded({0x1a0}), Arch::Unknown), StackEntryKind::Call);
  // A function that returns by the word it was entered on was called, and
  // faults: from its first block, past an allocation it takes back, or where
  // ways that never touch the stack pointer meet.
  const auto Returning = [&](std::vector<MedOp> Before) {
    MedFunc Func = Guarded({0x1a0});
    auto &Ops = Func.Blocks[0].Ops;
    llvm::append_range(Ops, Before);
    Ops.push_back(op(NdOp::RETURN, MedVar{}, temp(9, X64)));
    return Func;
  };
  EXPECT_EQ(Kind(Returning({})), StackEntryKind::Call);
  const MedOp Below =
      op(NdOp::INT_SUB, reg(1, X64), reg(0, X64), MedVar::makeConst(0x10, 8));
  EXPECT_EQ(Kind(Returning({Below, op(NdOp::INT_ADD, reg(2, X64), reg(1, X64),
                                      MedVar::makeConst(0x10, 8))})),
            StackEntryKind::Call);
  MedFunc Meets = Returning({});
  for (int Id : {1, 2, 3}) {
    MedBlock Block;
    Block.Id = Id;
    Block.StartAddr = Meets.Entry + 0x10 * Id;
    Block.Preds = Id == 3 ? std::vector<int>{1, 2} : std::vector<int>{0};
    Meets.Blocks.push_back(std::move(Block));
  }
  Meets.Blocks[3].Ops.push_back(Meets.Blocks[0].Ops.back());
  Meets.Blocks[0].Ops.pop_back();
  EXPECT_EQ(Kind(Meets), StackEntryKind::Call);
  // One that returns on the stack of the context it resumes was not, nor one
  // whose return is dead.
  EXPECT_EQ(Kind(Returning({op(NdOp::LOAD, reg(1, X64), temp(2, X64))})),
            StackEntryKind::ProcessEntry);
  EXPECT_EQ(Kind(Returning({Below})), StackEntryKind::ProcessEntry);
  MedFunc Ended = Returning({});
  Ended.Blocks[0].Ops.back().Dead = true;
  EXPECT_EQ(Kind(Ended), StackEntryKind::ProcessEntry);
  // The processor pushes five words on an aligned stack: a handler's record
  // puts the stack pointer eight bytes off whatever its accesses need.
  MedFunc Interrupt = Guarded({0x1a0});
  Interrupt.ExceptionMetadata =
      belowAMachineFrame(/*ErrorCode=*/false).ExceptionMetadata;
  Interrupt.Entry = Interrupt.Blocks[0].StartAddr =
      Interrupt.ExceptionMetadata->CodeRange.Begin;
  EXPECT_EQ(Kind(Interrupt), StackEntryKind::Call);
  // A stub that pushed more before it jumped here left it anywhere.
  Interrupt.ExceptionMetadata->UnwindOperations.front().CodeOffset = 0;
  EXPECT_EQ(Kind(Interrupt), StackEntryKind::ProcessEntry);
}

TEST(EntryMachineFrame, TheRecordSaysWhereTheFrameLies) {
  const auto Read = [](const MedFunc &Func) {
    return x64EntryMachineFrame(*Func.ExceptionMetadata);
  };
  // RIP, CS, RFLAGS, RSP and SS, and the error code below them.
  MedFunc Plain = belowAMachineFrame(/*ErrorCode=*/false);
  auto Frame = Read(Plain);
  ASSERT_TRUE(Frame.has_value());
  EXPECT_EQ(Frame->Bytes, 0x28u);
  EXPECT_EQ(Frame->StubBytes, 0u);
  EXPECT_EQ(Frame->DeclaredAt, 0u);
  EXPECT_FALSE(Frame->HasErrorCode);
  Frame = Read(belowAMachineFrame(/*ErrorCode=*/true));
  ASSERT_TRUE(Frame.has_value());
  EXPECT_EQ(Frame->Bytes, 0x30u);
  EXPECT_TRUE(Frame->HasErrorCode);
  // What a stub pushed before it jumped here lies below the frame.
  MedFunc Stub = belowAMachineFrame(/*ErrorCode=*/true);
  auto &Codes = Stub.ExceptionMetadata->UnwindOperations;
  Codes.front().CodeOffset = 0;
  UnwindOperation Allocation;
  Allocation.Kind = UnwindOperationKind::AllocateLarge;
  Allocation.StackOffset = 0x158;
  Codes.insert(Codes.begin(), Allocation);
  Frame = Read(Stub);
  ASSERT_TRUE(Frame.has_value());
  EXPECT_EQ(Frame->StubBytes, 0x160u);
  EXPECT_EQ(Frame->Bytes, 0x190u);
  // An epilogue's codes say nothing of the entry.
  UnwindOperation Epilogue;
  Epilogue.Kind = UnwindOperationKind::Epilog;
  Codes.insert(Codes.begin(), Epilogue);
  EXPECT_EQ(Read(Stub)->Bytes, 0x190u);
  // Declared behind the first instructions, it is the first declaration.
  MedFunc Late = belowAMachineFrame(/*ErrorCode=*/false);
  Late.ExceptionMetadata->UnwindOperations.front().CodeOffset = 9;
  Late.ExceptionMetadata->UnwindOperations.back().CodeOffset = 5;
  Frame = Read(Late);
  ASSERT_TRUE(Frame.has_value());
  EXPECT_EQ(Frame->DeclaredAt, 5u);
  EXPECT_EQ(Frame->Bytes, 0x28u);
  Late.ExceptionMetadata->UnwindOperations.front().CodeOffset = 5;
  EXPECT_FALSE(Read(Late).has_value());
  // No frame, one below another operation, an unknown form, another table.
  MedFunc None = belowAMachineFrame(/*ErrorCode=*/false);
  None.ExceptionMetadata->UnwindOperations.pop_back();
  EXPECT_FALSE(Read(None).has_value());
  MedFunc Below = belowAMachineFrame(/*ErrorCode=*/false);
  std::swap(Below.ExceptionMetadata->UnwindOperations.front(),
            Below.ExceptionMetadata->UnwindOperations.back());
  EXPECT_FALSE(Read(Below).has_value());
  MedFunc Unknown = belowAMachineFrame(/*ErrorCode=*/false);
  Unknown.ExceptionMetadata->UnwindOperations.back().OpInfo = 2;
  EXPECT_FALSE(Read(Unknown).has_value());
  Plain.ExceptionMetadata->Encoding = ExceptionEncoding::ARM64Unpacked;
  EXPECT_FALSE(Read(Plain).has_value());
}

TEST(EntryMachineFrame, AFrameTheFunctionPushedWasNotThereBefore) {
  const MedFunc Late = [] {
    MedFunc Func = belowAMachineFrame(/*ErrorCode=*/false);
    Func.ExceptionMetadata->UnwindOperations.front().CodeOffset = 9;
    Func.ExceptionMetadata->UnwindOperations.back().CodeOffset = 5;
    return Func;
  }();
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  const auto Bytes =
      [&](std::initializer_list<std::pair<uint32_t, uint64_t>> Writes) {
        LowBlock Block;
        for (const auto &[At, Register] : Writes) {
          LowOp Op;
          Op.Opcode = NdOp::COPY;
          Op.Addr = Late.Entry + At;
          Op.Output = NdVar::reg(Register, 8);
          Op.addInput(NdVar::reg(Register, 8));
          Block.Ops.push_back(Op);
        }
        return x64EntryMachineFrameBytes(*Late.ExceptionMetadata, Late.Entry,
                                         Block);
      };
  // The declaration's own instruction and those after it build on the frame.
  EXPECT_EQ(Bytes({{0, 0}, {5, TRI.StackPointer}}), 0x28u);
  EXPECT_EQ(Bytes({{0, TRI.StackPointer}, {5, 0}}), 0u);
  EXPECT_EQ(Bytes({{0, 0}, {4, TRI.StackPointer}, {5, 0}}), 0u);
  // Code that never gets there declares nothing.
  EXPECT_EQ(Bytes({{0, 0}}), 0u);
  EXPECT_EQ(
      x64EntryMachineFrameBytes(*Late.ExceptionMetadata, Late.Entry + 1, {}),
      0u);
}
} // namespace
