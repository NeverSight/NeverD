//===- CallRegisterUnreadTests.cpp - Callee input observation proofs -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Distinguishes absent observations from argument and may-write heuristics.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ARMCallRegisters.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/DirectTailCall.h"
#include "neverd/ir/low/RetainedCallReads.h"
#include "neverd/ir/low/X86/X64HomeSlots.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

constexpr unsigned Scratch = 8;
constexpr GPRFamilyMask ScratchBit = GPRFamilyMask{1} << Scratch;

LocalRegisterEffect body(std::vector<RegisterStep> Steps) {
  LocalRegisterEffect Effect;
  Effect.Blocks.push_back({std::move(Steps), {}});
  return Effect;
}

bool unread(const std::map<va_t, GPRFamilyMask> &Proof, va_t Entry) {
  const auto It = Proof.find(Entry);
  return It != Proof.end() && (It->second & ScratchBit);
}

TEST(CallRegisterUnread, AArch64FixedCallDoesNotKillAForwardedWord) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  LowFunc F;
  F.Entry = 0x1000;
  LowBlock &B = F.Blocks.emplace_back();
  B.Id = 0;
  B.StartAddr = F.Entry;
  LowOp Call;
  Call.Addr = F.Entry;
  Call.Opcode = NdOp::CALL;
  Call.addInput(NdVar::address(0x2000, 8));
  LowOp Write;
  Write.Addr = F.Entry + 4;
  Write.Opcode = NdOp::COPY;
  Write.Output = NdVar::reg(a64reg::X2, 8);
  Write.addInput(NdVar::scalar(1, 8));
  LowOp Return;
  Return.Addr = F.Entry + 8;
  Return.Opcode = NdOp::RETURN;
  B.Ops = {Call, Write, Return};
  constexpr GPRFamilyMask Node = 1u << 2;
  const std::map<va_t, GPRFamilyMask> Unary = {{0x2000, 1}};
  const auto Proof = unreadAArch64Arguments(Image, F, Unary);
  EXPECT_EQ(Proof & Node, Node);
  EXPECT_EQ(Proof & 3, 0u); // X0/X1 can still carry implicit results.
  EXPECT_EQ(unreadAArch64Arguments(Image, F, {}) & Node, 0u);
  EXPECT_EQ(unreadAArch64Arguments(Image, F, {{0x2000, Node}}) & Node, 0u);
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F) & Node, 0u);
  // A void result permits proving X0 unread, but only a known direct
  // call contract can exclude an observation by the helper.
  const std::map<va_t, GPRFamilyMask> NoArgs = {{0x2000, 0}};
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F, &NoArgs) & 1, 1u);
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F, &Unary) & 1, 0u);
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F) & 1, 0u);
  // AAPCS64 permits the unary callee to preserve x2. Reading even w2
  // afterwards still observes part of the entry word.
  B.Ops[1].Opcode = NdOp::INT_ZEXT;
  B.Ops[1].Inputs[0] = NdVar::reg(a64reg::X2, 4);
  EXPECT_EQ(unreadAArch64Arguments(Image, F, Unary) & Node, 0u);
  B.Ops[1].Inputs[0] = NdVar::reg(a64reg::X0, 4);
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F, &NoArgs) & 1, 0u);
  // A verified callee writes X0 before the caller reads W0. Its entry
  // precedes the caller; the proof must still be for the caller's body.
  B.Ops[0].Inputs[0] = NdVar::address(0x800, 8);
  RegisterStep Overwrite;
  Overwrite.Kills = 1;
  auto Leaf = body({Overwrite});
  const LocalRegisterEffectRefs Callees = {{0x800, &Leaf}};
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F, nullptr, Callees) & 1, 1u);
  Leaf.Blocks.front().Steps.front().Reads[0] = 4;
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F, nullptr, Callees) & 1, 0u);
  Leaf = body({Overwrite});
  B.Ops[1].Inputs[0] = NdVar::reg(a64reg::X1, 4);
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F, nullptr, Callees) & 2, 0u);
  Leaf.Incomplete = true;
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F, nullptr, Callees) & 1, 0u);
  B.Ops[1] = Write;
  B.Ops[0].Opcode = NdOp::INDIR_CALL;
  B.Ops[0].Inputs[0] = NdVar::reg(a64reg::X9, 8);
  EXPECT_EQ(unreadAArch64Arguments(Image, F, Unary) & Node, 0u);
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F, &NoArgs) & 1, 0u);
  B.Ops[0] = Call;
  F.UnsafeIndirectBranchAddresses.insert(F.Entry);
  EXPECT_EQ(unreadAArch64Arguments(Image, F, Unary), 0u);
}

TEST(CallRegisterUnread, AArch64ResultIsObservedOnEveryExit) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  LowFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(3);
  auto &Entry = F.Blocks.front();
  Entry.Id = 0;
  Entry.StartAddr = F.Entry;
  Entry.Succs = {1, 2};
  LowOp Branch;
  Branch.Addr = F.Entry;
  Branch.Opcode = NdOp::COND_BR;
  Branch.addInput(NdVar::address(0x1020, 8));
  Branch.addInput(NdVar::reg(a64reg::X2, 4));
  Entry.Ops.push_back(Branch);
  for (int I : {1, 2}) {
    auto &Arm = F.Blocks[I];
    Arm.Id = I;
    Arm.StartAddr = I == 1 ? F.Entry + 4 : 0x1020;
    Arm.Preds = {0};
    LowOp Write;
    Write.Addr = Arm.StartAddr;
    Write.Opcode = NdOp::COPY;
    Write.Output = NdVar::reg(a64reg::X0, 8);
    Write.addInput(NdVar::scalar(I, 8));
    LowOp Return;
    Return.Addr = Arm.StartAddr + 4;
    Return.Opcode = NdOp::RETURN;
    Arm.Ops = {Write, Return};
  }
  // X0 is replaced on both arms. X1 can be an implicit second result.
  EXPECT_EQ(unreadAArch64Arguments(Image, F, {}) & 7, 1u);
  auto &Second = F.Blocks[2].Ops.front();
  Second.Inputs[0] = NdVar::reg(a64reg::X0, 4);
  Second.Opcode = NdOp::INT_ZEXT;
  EXPECT_EQ(unreadAArch64Arguments(Image, F, {}) & 1, 0u);
  F.Blocks[2].Ops.erase(F.Blocks[2].Ops.begin());
  EXPECT_EQ(unreadAArch64Arguments(Image, F, {}) & 1, 0u);
  EXPECT_EQ(unreadAArch64VoidArguments(Image, F) & 1, 1u);
}

TEST(CallRegisterUnread, AFullOverwriteStopsReadsAcrossEmptySteps) {
  RegisterStep First, Overwrite, Last;
  First.Reads[Scratch] = 1;
  First.LowWrites[Scratch] = 2;
  Overwrite.Kills = ScratchBit;
  Last.Reads[Scratch] = 8;
  Last.Reads[Scratch + 1] = 4;
  auto Effect = body({First, {}, Overwrite, {}, Last});
  joinPlainSteps(Effect);
  const auto &Steps = Effect.Blocks.front().Steps;
  ASSERT_EQ(Steps.size(), 1u);
  EXPECT_EQ(Steps.front().Reads[Scratch], 1);
  EXPECT_EQ(Steps.front().LowWrites[Scratch], 2);
  EXPECT_EQ(Steps.front().Kills, ScratchBit);
  EXPECT_EQ(Steps.front().Reads[Scratch + 1], 4);
}

TEST(CallRegisterUnread, OnlyAnOverwrittenByteFeedsTheLowResult) {
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X64));
  Dec.setStrict(true);
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  constexpr auto Source = x86reg::RDX / 8;
  const auto Check = [&](llvm::ArrayRef<uint8_t> Bytes, unsigned Expected,
                         unsigned Pointer = 8) {
    LowFunc F;
    F.Entry = 0x1000;
    auto &Block = F.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = F.Entry;
    for (size_t I = 0; I < Bytes.size();) {
      DecodedInsn Insn{};
      const auto Size = Dec.decodeOneForLift(Bytes.data() + I, Bytes.size() - I,
                                             F.Entry + I, Insn);
      ASSERT_GT(Size, 0U);
      std::vector<LowOp> Ops;
      Dec.liftToLow(Insn, Ops);
      Block.InstructionBoundaries.push_back({F.Entry + I,
                                             static_cast<uint16_t>(Size),
                                             Block.Ops.size(), Ops.size()});
      Block.Ops.insert(Block.Ops.end(), Ops.begin(), Ops.end());
      I += Size;
    }
    std::map<va_t, LocalRegisterEffect> Bodies;
    Bodies.emplace(F.Entry, localRegisterEffect(Image, F));
    const auto Summary =
        solveCallRegisterEffects(Bodies, GPRFamilyMask{1} << (x86reg::RSI / 8),
                                 GPRFamilyMask{1} << Source);
    ASSERT_TRUE(Summary.EntryReads.contains(F.Entry));
    EXPECT_EQ(Summary.EntryReads.at(F.Entry)[Source], Expected);
    EXPECT_EQ(Summary.EntryReads.at(F.Entry)[x86reg::RDI / 8], Pointer);
    const auto Physical =
        proveUnreadCallRegisters({{F.Entry, &Bodies.at(F.Entry)}});
    ASSERT_TRUE(Physical.contains(F.Entry));
    EXPECT_FALSE(provesUnread(Physical.at(F.Entry), Source, 8));
  };
  // mov dl, [rdi]. Only the low byte of edx + 5 is subsequently used.
  Check({0x8a, 0x17, 0x8d, 0x72, 5, 0x40, 0x0f, 0xb6, 0xc6, 0xc3}, 0);
  // A direct copy has the same property.
  Check({0x8a, 0x17, 0x89, 0xd6, 0x40, 0x0f, 0xb6, 0xc6, 0xc3}, 0);
  // A whole use, including one producing flags, still needs the high bits.
  Check({0x8a, 0x17, 0x8d, 0x72, 5, 0x89, 0xf0, 0xc3}, 8);
  Check({0x8a, 0x17, 0x8d, 0x72, 5, 0x85, 0xf6, 0x40, 0x0f, 0xb6, 0xc6, 0xc3},
        8);
  // The return itself exposes eax. A memory read observes the whole address.
  Check({0x8a, 0x17, 0x8d, 0x42, 5, 0xc3}, 8);
  Check({0x8a, 0x17, 0x8d, 0x72, 5, 0x0f, 0xb6, 0x06, 0xc3}, 8);
  // Reading the original source independently must survive the transfer.
  Check({0x8a, 0x17, 0x89, 0xd6, 0x40, 0x0f, 0xb6, 0xc6, 0x01, 0xd0, 0xc3}, 4);
  // Without a local write the argument retains its original access width.
  Check({0x8d, 0x72, 5, 0x40, 0x0f, 0xb6, 0xc6, 0xc3}, 8, 0);
  Check({0x89, 0xd6, 0x40, 0x0f, 0xb6, 0xc6, 0xc3}, 4, 0);
}

TEST(CallRegisterUnread, AHighByteWriteChangesTheVariadicWord) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  constexpr va_t Target = 0x2000;
  LocalRegisterEffect Homes;
  Homes.VariadicFrom = 1;
  LowFunc Jump;
  Jump.Entry = 0x1000;
  auto &Block = Jump.Blocks.emplace_back();
  Block.Id = 0;
  Block.StartAddr = Jump.Entry;
  Block.Ops = directTailCallOperations(Arch::X64, Jump.Entry + 2, Target);
  LowOp Move;
  Move.Opcode = NdOp::COPY;
  Move.Addr = Jump.Entry;
  Move.addInput(NdVar::cst(7, 1));
  Block.Ops.insert(Block.Ops.begin(), Move);
  Block.InstructionBoundaries = {
      {Jump.Entry, 2, 0, 1, InstructionMode::Default},
      {Jump.Entry + 2, 5, 1, 2, InstructionMode::Default,
       LowInstructionControl::TailCall}};

  // CH is part of the named count. Both DL and DH belong to the first
  // unnamed word, even though only DL contributes to LowWrites.
  for (const auto Byte : {x86reg::RCX + 1, x86reg::RDX, x86reg::RDX + 1}) {
    SCOPED_TRACE(Byte);
    Block.Ops.front().Output = NdVar::reg(Byte, 1);
    auto Effect = localRegisterEffect(Image, Jump);
    ASSERT_TRUE(Effect.StackTailCallees.count(Target));
    LocalRegisterEffect Calls;
    const auto Caller = Jump.Entry + 0x100;
    const auto Forwards = [&] {
      return !x64VariadicTails(
                  {{Jump.Entry, &Effect}, {Target, &Homes}, {Caller, &Calls}},
                  [&](va_t Entry, auto Visit) {
                    EXPECT_EQ(Entry, Jump.Entry);
                    Visit(CallRegisterBodyView(Jump));
                  })
                  .empty();
    };
    EXPECT_EQ(Forwards(), Byte == x86reg::RCX + 1);
    // When the caller supplies every unnamed word, a low byte can be
    // merged with its entry value. DH still cannot stand for that merge.
    auto &Steps = Calls.Blocks.emplace_back().Steps;
    Steps.resize(2);
    Steps.back().Callee = Jump.Entry;
    for (uint64_t Register : {x86reg::RDX, x86reg::R8, x86reg::R9})
      Steps.front().Kills |= GPRFamilyMask{1} << (Register / 8);
    EXPECT_EQ(Forwards(), Byte != x86reg::RDX + 1);
    Steps.front().Kills &= ~(GPRFamilyMask{1} << (x86reg::R8 / 8));
    EXPECT_EQ(Forwards(), Byte == x86reg::RCX + 1);
    Steps.front().Kills |= GPRFamilyMask{1} << (x86reg::R8 / 8);
    Steps.push_back(Steps.back());
    EXPECT_EQ(Forwards(), Byte == x86reg::RCX + 1);
    Steps.pop_back();
    Effect.BodyUnknown = true;
    EXPECT_FALSE(Forwards());
  }
}

TEST(CallRegisterUnread, APartialTailNeedsAllTheOuterCallersWords) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  constexpr va_t Target = 0x2000;
  const auto Tail = [](va_t Entry, va_t To, bool Partial) {
    LowFunc F;
    F.Entry = Entry;
    auto &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.StartAddr = Entry;
    const uint8_t Length = Partial ? 2 : 5;
    B.Ops = directTailCallOperations(Arch::X64, Entry + Length, To);
    LowOp Move;
    Move.Opcode = NdOp::COPY;
    Move.Addr = Entry;
    Move.Output =
        Partial ? NdVar::reg(x86reg::RDX, 1) : NdVar::reg(x86reg::RCX, 4);
    Move.addInput(NdVar::cst(5, Move.Output.Size));
    B.Ops.insert(B.Ops.begin(), Move);
    B.InstructionBoundaries = {{Entry, Length, 0, 1, InstructionMode::Default},
                               {Entry + Length, 5, 1, 2,
                                InstructionMode::Default,
                                LowInstructionControl::TailCall}};
    return F;
  };
  auto Inner = Tail(0x1000, Target, true);
  auto Outer = Tail(0x3000, Inner.Entry, false);
  LocalRegisterEffect Homes;
  Homes.VariadicFrom = 1;
  auto I = localRegisterEffect(Image, Inner);
  auto O = localRegisterEffect(Image, Outer);
  RegisterStep Prepare, Enter;
  for (uint64_t Register : {x86reg::RDX, x86reg::R8, x86reg::R9})
    Prepare.Kills |= GPRFamilyMask{1} << (Register / 8);
  Enter.Callee = Outer.Entry;
  auto Caller = body({Prepare, Enter});
  LocalRegisterEffectRefs Effects{{Target, &Homes},
                                  {Inner.Entry, &I},
                                  {Outer.Entry, &O},
                                  {0x4000, &Caller}};
  const auto Forward = [&] {
    return x64VariadicTails(Effects, [&](va_t Entry, auto Visit) {
      Visit(CallRegisterBodyView(Entry == Inner.Entry ? Inner : Outer));
    });
  };
  const std::vector<std::pair<va_t, va_t>> Both{{Inner.Entry, Target},
                                                {Outer.Entry, Inner.Entry}};
  EXPECT_EQ(Forward(), Both);
  Effects.erase(0x4000);
  EXPECT_TRUE(Forward().empty());
  Effects.emplace(0x4000, &Caller);
  auto Other = body({Prepare, Enter});
  Effects.emplace(0x5000, &Other);
  auto &Steps = Other.Blocks.front().Steps;
  for (const va_t Entry : {Outer.Entry, Inner.Entry}) {
    Steps.back().Callee = Entry;
    EXPECT_EQ(Forward(), Both);
    Steps.front().Kills &= ~(GPRFamilyMask{1} << (x86reg::R8 / 8));
    EXPECT_TRUE(Forward().empty());
    Steps.front() = Prepare;
    Other.Incomplete = true;
    EXPECT_TRUE(Forward().empty());
    Other.Incomplete = false;
    Steps.back().FixedArguments.emplace();
    EXPECT_TRUE(Forward().empty());
    Steps.back().FixedArguments.reset();
  }
}

TEST(CallRegisterUnread, AVariadicHomeNeedsTheWholeIncomingWord) {
  constexpr va_t Caller = 0x1000, Wrapper = 0x2000, Target = 0x3000;
  constexpr unsigned First = x86reg::RDX / 8, Middle = x86reg::R8 / 8,
                     Last = x86reg::R9 / 8;
  constexpr GPRFamilyMask Words = (GPRFamilyMask{1} << First) |
                                  (GPRFamilyMask{1} << Middle) |
                                  (GPRFamilyMask{1} << Last);
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  X64ArgumentReads Reads(Image, {});
  LocalRegisterEffect Calls, HandsOn, Homes;
  Calls.Blocks.resize(2);
  // The second block can be entered independently, as in an SEH handler.
  // The preparation and the call are both in that block.
  auto &Handler = Calls.Blocks.back().Steps;
  Handler.resize(3);
  Handler[0].Kills = Words;
  Handler[2].Callee = Wrapper;
  HandsOn.Blocks.resize(1);
  auto &Body = HandsOn.Blocks.front().Steps;
  Body.resize(2);
  Body.back().Callee = Target;
  HandsOn.Callees.insert(Target);
  HandsOn.StackArgs = HandsOn.ExactStackArgs = 5;
  Homes.VariadicFrom = 1;
  const LocalRegisterEffectRefs Effects{
      {Caller, &Calls}, {Wrapper, &HandsOn}, {Target, &Homes}};
  const auto Settle = [&] { return settleX64HomeSpills(Effects, Reads); };
  const auto Settled = Settle();
  ASSERT_TRUE(Settled.count(Wrapper));
  const auto &Steps = Settled.at(Wrapper).Blocks.front().Steps;
  ASSERT_EQ(Steps.size(), Body.size());
  EXPECT_EQ(Steps.back().Reads[First], 8);
  EXPECT_EQ(Steps.back().Reads[Middle], 8);
  EXPECT_EQ(Steps.back().Reads[Last], 8);
  EXPECT_EQ(Steps.back().Reads[x86reg::RCX / 8], 0);
  EXPECT_EQ(Body.back().Reads[First], 0);

  Handler[0].Kills &= ~(GPRFamilyMask{1} << Middle);
  EXPECT_FALSE(Settle().count(Wrapper));
  Handler[0].LowWrites[Middle] = 1;
  EXPECT_FALSE(Settle().count(Wrapper));
  Handler[0].LowWrites[Middle] = 0;
  Handler[0].Kills = Words;
  Handler[1].UnknownCall = true;
  EXPECT_FALSE(Settle().count(Wrapper));
  Handler[1].UnknownCall = false;
  Calls.Blocks.front().Steps.push_back(Handler.back());
  EXPECT_FALSE(Settle().count(Wrapper));
  Calls.Blocks.front().Steps.clear();
  Body.front().LowWrites[First] = 1;
  EXPECT_FALSE(Settle().count(Wrapper));
  Body.front().LowWrites[First] = 0;
  Body.front().UnknownCall = true;
  EXPECT_FALSE(Settle().count(Wrapper));
  Body.front().UnknownCall = false;
  HandsOn.ExactStackArgs = 0;
  EXPECT_FALSE(Settle().count(Wrapper));
  HandsOn.ExactStackArgs = 5;
  Homes.Incomplete = true;
  EXPECT_FALSE(Settle().count(Wrapper));
}

TEST(CallRegisterUnread, EveryPathMustPrepareTheVariadicWords) {
  constexpr va_t Caller = 0x1000, Wrapper = 0x2000, Target = 0x3000;
  constexpr unsigned First = x86reg::RDX / 8, Middle = x86reg::R8 / 8,
                     Last = x86reg::R9 / 8;
  constexpr GPRFamilyMask Words = (GPRFamilyMask{1} << First) |
                                  (GPRFamilyMask{1} << Middle) |
                                  (GPRFamilyMask{1} << Last);
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  X64ArgumentReads Reads(Image, {});
  LocalRegisterEffect Calls, HandsOn, Homes;
  Calls.BodyUnknown = HandsOn.BodyUnknown = false;
  Calls.Blocks.resize(4);
  auto &Blocks = Calls.Blocks;
  Blocks[0].Succs = {1, 2};
  Blocks[1].Succs = Blocks[2].Succs = {3};
  Blocks[1].Steps.resize(1);
  Blocks[2].Steps.resize(2);
  Blocks[1].Steps[0].Kills = Blocks[2].Steps[0].Kills = Words;
  Blocks[3].Steps.resize(1);
  Blocks[3].Steps[0].Callee = Wrapper;
  auto &Body = HandsOn.Blocks;
  Body.resize(2);
  Body[0].Succs = {1};
  Body[0].Steps.resize(1);
  Body[1].Steps.resize(1);
  Body[1].Steps[0].Callee = Target;
  HandsOn.Callees.insert(Target);
  HandsOn.StackArgs = HandsOn.ExactStackArgs = 5;
  Homes.VariadicFrom = 1;
  const LocalRegisterEffectRefs Effects{
      {Caller, &Calls}, {Wrapper, &HandsOn}, {Target, &Homes}};
  const auto Settle = [&] { return settleX64HomeSpills(Effects, Reads); };
  const auto Settled = Settle();
  ASSERT_TRUE(Settled.count(Wrapper));
  const auto &Result = Settled.at(Wrapper).Blocks;
  for (const unsigned Family : {First, Middle, Last}) {
    EXPECT_EQ(Result[1].Steps[0].Reads[Family], 8);
    EXPECT_EQ(Result[0].Steps[0].Reads[Family], 0);
    EXPECT_EQ(Body[1].Steps[0].Reads[Family], 0);
  }
  Blocks[2].Steps[0].Kills &= ~(GPRFamilyMask{1} << Middle);
  Blocks[2].Steps[1].LowWrites[Middle] = 1;
  EXPECT_FALSE(Settle().count(Wrapper));
  Blocks[2].Steps[0].Kills = Words;
  EXPECT_TRUE(Settle().count(Wrapper));
  Blocks[2].Steps[1].UnknownCall = true;
  EXPECT_FALSE(Settle().count(Wrapper));
  // A call on a backedge invalidates a setup on the first iteration.
  Blocks[0].Succs = {1};
  Blocks[0].Steps = Blocks[1].Steps;
  Blocks[1].Steps.clear();
  Blocks[1].Succs = {3, 2};
  Blocks[2].Steps[0].Kills = 0;
  Blocks[2].Succs = {1};
  EXPECT_FALSE(Settle().count(Wrapper));
  Blocks[2].Steps[1].UnknownCall = false;
  EXPECT_TRUE(Settle().count(Wrapper));
  Calls.UnknownObservers = true;
  EXPECT_FALSE(Settle().count(Wrapper));
  Calls.UnknownObservers = false;
  HandsOn.BodyUnknown = true;
  EXPECT_FALSE(Settle().count(Wrapper));
  HandsOn.BodyUnknown = false;
  Body[0].Steps[0].LowWrites[First] = 1;
  EXPECT_FALSE(Settle().count(Wrapper));
  Body[0].Steps[0].LowWrites[First] = 0;
  Body[0].Steps[0].UnknownCall = true;
  EXPECT_FALSE(Settle().count(Wrapper));
  // The wrapper can call the same prologue in either arm. Record both
  // sites, and never reuse entry words after a call on the same arm.
  Body[0].Steps[0].UnknownCall = false;
  Body[0].Succs = {1, 2};
  Body.push_back(Body[1]);
  Body[1].Steps.push_back(Body[2].Steps.front());
  const auto Fork = Settle();
  ASSERT_TRUE(Fork.count(Wrapper));
  const auto &Arms = Fork.at(Wrapper).Blocks;
  EXPECT_EQ(Arms[1].Steps[0].Reads[First], 8);
  EXPECT_EQ(Arms[1].Steps[1].Reads[First], 0);
  EXPECT_EQ(Arms[2].Steps[0].Reads[First], 8);
}

TEST(CallRegisterUnread, I386HighResultNeedsAFullWriteOnEveryPath) {
  // Branch after a call. Both arms write EDX, but neither a DX write nor
  // a read of the high byte on the other arm proves the incoming word dead.
  // Nor does a call of a function that takes an argument in EDX.
  LowFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(3);
  auto &Entry = F.Blocks[0];
  Entry.Id = 0;
  Entry.StartAddr = F.Entry;
  Entry.Succs = {1, 2};
  LowOp Call;
  Call.Addr = F.Entry;
  Call.Opcode = NdOp::CALL;
  Call.addInput(NdVar::address(0x2000, 4));
  LowOp Branch;
  Branch.Addr = F.Entry + 5;
  Branch.Opcode = NdOp::COND_BR;
  Branch.addInput(NdVar::address(0x1020, 4));
  Branch.addInput(NdVar::reg(x86reg::ZF, 1));
  Entry.Ops = {Call, Branch};
  Entry.InstructionBoundaries = {
      {F.Entry, 5, 0, 1, InstructionMode::Default, LowInstructionControl::Call},
      {Branch.Addr, 2, 1, 1, InstructionMode::Default,
       LowInstructionControl::Branch, LowInstructionControlFlag::Conditional}};
  for (int I : {1, 2}) {
    auto &Arm = F.Blocks[I];
    Arm.Id = I;
    Arm.StartAddr = I == 1 ? F.Entry + 7 : 0x1020;
    LowOp Copy;
    Copy.Addr = Arm.StartAddr;
    Copy.Opcode = NdOp::COPY;
    Copy.Output = NdVar::reg(x86reg::RDX, 4);
    Copy.addInput(NdVar::reg(x86reg::RSI, 4));
    Arm.Ops = {Copy};
    Arm.InstructionBoundaries = {
        {Copy.Addr, 2, 0, 1, InstructionMode::Default}};
  }
  EXPECT_TRUE(unreadPairResultSites(Arch::X86, F).contains(F.Entry));
  auto &Last = F.Blocks.back().Ops.front();
  Last.Output.Size = 2;
  EXPECT_TRUE(unreadPairResultSites(Arch::X86, F).empty());
  Last.Output.Size = 4;
  Last.Opcode = NdOp::INT_ZEXT;
  Last.Inputs[0] = NdVar::reg(x86reg::RDX + 1, 1);
  EXPECT_TRUE(unreadPairResultSites(Arch::X86, F).empty());
  Last = Call;
  Last.Addr = F.Blocks.back().StartAddr;
  F.Blocks.back().InstructionBoundaries.front().Control =
      LowInstructionControl::Call;
  EXPECT_TRUE(unreadPairResultSites(Arch::X86, F).contains(F.Entry));
  EXPECT_TRUE(unreadPairResultSites(Arch::X86, F, [&](const LowOp &Op) {
                return Op.Addr == Last.Addr;
              }).empty());
}

/// Blocks 0, 1, … of one function, each instruction one operation of 4 bytes
/// from 0x1000 on, except that an address check belongs to the load behind it.
struct TestBlock {
  std::vector<LowOp> Ops;
  std::vector<int> Succs;
};
LowFunc functionOf(llvm::ArrayRef<TestBlock> Blocks) {
  LowFunc F;
  F.Entry = 0x1000;
  va_t At = F.Entry;
  for (const TestBlock &Given : Blocks) {
    LowBlock &B = F.Blocks.emplace_back();
    B.Id = F.Blocks.size() - 1;
    B.StartAddr = At;
    B.Succs = Given.Succs;
    for (size_t I = 0; I < Given.Ops.size(); ++I) {
      LowInstructionBoundary Boundary;
      Boundary.Address = At;
      Boundary.Size = 4;
      Boundary.FirstOp = I;
      Boundary.OpCount = 1;
      if (Given.Ops[I].Opcode == NdOp::INTRINSIC) {
        B.Ops.push_back(Given.Ops[I++]);
        B.Ops.back().Addr = At;
        ++Boundary.OpCount;
      }
      B.Ops.push_back(Given.Ops[I]);
      B.Ops.back().Addr = At;
      switch (Given.Ops[I].Opcode) {
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
        Boundary.Control = LowInstructionControl::Call;
        break;
      case NdOp::COND_BR:
        Boundary.Control = LowInstructionControl::Branch;
        Boundary.ControlFlags = LowInstructionControlFlag::Conditional;
        break;
      case NdOp::RETURN:
        Boundary.Control = LowInstructionControl::Return;
        break;
      default:
        break;
      }
      B.InstructionBoundaries.push_back(Boundary);
      At += 4;
    }
  }
  return F;
}

LowOp operation(NdOp Opcode, NdVar Output, llvm::ArrayRef<NdVar> Inputs) {
  LowOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  for (const NdVar &Input : Inputs)
    Op.addInput(Input);
  return Op;
}
LowOp callOf(NdVar Target) {
  return operation(Target.isReg() ? NdOp::INDIR_CALL : NdOp::CALL, {}, Target);
}

TEST(CallRegisterUnread, ALocalByteMustReachTheMoveAlongEveryEdge) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  constexpr auto In = x86reg::R9 / 8, Out = x86reg::RSI / 8;
  static constexpr GPRFamilyMask Volatile = GPRFamilyMask{1} << Out;
  const auto Esi = NdVar::reg(x86reg::RSI, 4);
  const auto Set =
      operation(NdOp::COPY, NdVar::reg(x86reg::R9, 1), NdVar::cst(5, 1));
  const auto Copy = operation(NdOp::COPY, Esi, NdVar::reg(x86reg::R9, 4));
  const auto Extend =
      operation(NdOp::INT_ZEXT, NdVar::reg(x86reg::RSI, 8), Esi);
  const auto Byte = operation(NdOp::INT_ZEXT, NdVar::reg(x86reg::RAX, 4),
                              NdVar::reg(x86reg::RSI, 1));
  const auto Whole = operation(NdOp::COPY, NdVar::reg(x86reg::RAX, 4), Esi);
  const auto Return = operation(NdOp::RETURN, {}, {});
  const auto Branch =
      operation(NdOp::COND_BR, {},
                {NdVar::address(0x100c, 8), NdVar::reg(x86reg::ZF, 1)});
  const auto Jump = operation(NdOp::BRANCH, {}, NdVar::address(0x1014, 8));
  auto F = functionOf({{{Branch}, {1, 2}},
                       {{Set, Jump}, {3}},
                       {{Set, Branch}, {2, 3}},
                       {{Copy, Extend}, {4}},
                       {{Byte, Return}, {}}});
  F.Blocks[1].InstructionBoundaries.back().Control =
      LowInstructionControl::Branch;
  auto &Move = F.Blocks[3];
  Move.Ops[1].Addr = Move.Ops[0].Addr;
  Move.InstructionBoundaries.resize(1);
  Move.InstructionBoundaries.front().OpCount = 2;
  Move.InstructionBoundaries.front().Size = 8;
  for (const auto &B : F.Blocks)
    for (int Succ : B.Succs)
      F.Blocks[Succ].Preds.push_back(B.Id);
  const auto Check = [&](unsigned Expected, GPRFamilyMask Clobbers = Volatile,
                         const std::map<va_t, GPRReadWidths> &Fixed = {}) {
    std::map<va_t, LocalRegisterEffect> Bodies;
    Bodies.emplace(F.Entry, localRegisterEffect(Image, F));
    const auto Summary = solveCallRegisterEffects(
        Bodies, Clobbers, GPRFamilyMask{1} << In, {}, Fixed);
    ASSERT_TRUE(Summary.EntryReads.contains(F.Entry));
    EXPECT_EQ(Summary.EntryReads.at(F.Entry)[In], Expected);
  };
  Check(0);
  Check(4, 0); // The caller can observe a preserved destination on return.
  F.Blocks[2].Ops[0].Output = NdVar::reg(x86reg::R8, 1);
  Check(4);
  F.Blocks[2].Ops[0].Output = Set.Output;
  F.OrdinaryModuleAnalysisRoots.insert(Move.StartAddr);
  Check(4);
  F.OrdinaryModuleAnalysisRoots.clear();
  Check(0);
  auto &End = F.Blocks.back();
  End.Ops.front() = Whole;
  End.Ops.front().Addr = End.StartAddr;
  Check(4);
  End.Ops.front() = callOf(NdVar::address(0x2000, 8));
  End.Ops.front().Addr = End.StartAddr;
  End.InstructionBoundaries.front().Control = LowInstructionControl::Call;
  Check(4); // An omitted callee can see every byte.
  GPRReadWidths Reads{};
  Reads[Out] = 1;
  Check(0, Volatile, {{0x2000, Reads}});
  Reads[Out] = 4;
  Check(4, Volatile, {{0x2000, Reads}});
  End.Ops.front() = callOf(NdVar::reg(x86reg::RAX, 8));
  End.Ops.front().Addr = End.StartAddr;
  Check(4);
}

/// A register that hands over neither arguments nor results.
constexpr uint64_t OtherRegister = 0x80;
/// The registers of a pair result, and what can happen to them.
struct ResultPair {
  const Arch A;
  const NdVar Low = NdVar::reg(getTargetRegInfo(A).IntReturnReg, 4);
  const NdVar High = NdVar::reg(getTargetRegInfo(A).IntReturnReg2, 4);
  const NdVar Other = NdVar::reg(OtherRegister, 4);
  const LowOp Call = callOf(NdVar::address(0x2000, 4));
  const LowOp Test = operation(
      NdOp::COND_BR, {}, {NdVar::address(0x1000, 4), NdVar::tmp(0x10000, 1)});
  const LowOp Return = operation(NdOp::RETURN, {}, {});
  const LowOp Join = operation(NdOp::INT_OR, Other, {Low, High});

  static LowOp write(NdVar Register) {
    return operation(NdOp::COPY, Register, NdVar::cst(5, 4));
  }
  LowOp read(NdVar Register) const {
    return operation(NdOp::COPY, Other, Register);
  }
  static LowOp change(NdVar Register) {
    return operation(NdOp::INT_ADD, Register, {Register, NdVar::cst(5, 4)});
  }
};
/// The machines whose calls the proof covers. Only MIPS passes no argument in
/// its result registers.
constexpr Arch PairMachines[] = {Arch::ARM, Arch::X86, Arch::MIPS32EL,
                                 Arch::PPC32, Arch::RISCV32};

TEST(CallRegisterUnread, APairEndsWhereNothingCanTakeBothWords) {
  // f(); Between; g(); return;
  constexpr va_t First = 0x1000, Second = 0x1008;
  for (const Arch A : PairMachines) {
    SCOPED_TRACE(getArchName(A));
    const ResultPair P{A};
    for (const NdVar Target : {P.Call.Inputs[0], P.Other}) {
      const auto ends = [&](LowOp Between, NdVar Next) {
        const auto Sites = unreadPairResultSites(
            A, functionOf(
                   {{{callOf(Target), Between, callOf(Next), P.Return}, {}}}));
        // The last result may be the function's own, but goes around no loop.
        EXPECT_TRUE(Sites.count(Second));
        return Sites.count(First) != 0;
      };
      // Nobody can tell a result handed on without a move from one that is
      // dropped, so a further call takes none.
      const NdVar Direct = P.Call.Inputs[0];
      EXPECT_TRUE(ends(P.read(P.Other), Direct));
      EXPECT_TRUE(ends(P.read(P.Low), Direct));
      EXPECT_TRUE(ends(P.change(P.Low), Direct));
      EXPECT_TRUE(ends(P.write(P.Low), Direct));
      EXPECT_TRUE(ends(P.write(P.High), Direct));
      // Both words are read, one of them for where to go on.
      EXPECT_FALSE(ends(P.Join, Direct));
      EXPECT_FALSE(ends(P.read(P.Low), P.High));

      // The next call is known to take the high word.
      const auto stays = [&](LowOp Between) {
        return !unreadPairResultSites(
                    A,
                    functionOf(
                        {{{callOf(Target), Between, P.Call, P.Return}, {}}}),
                    [&](const LowOp &Op) { return Op.Addr == Second; })
                    .count(First);
      };
      const bool Handed = A != Arch::MIPS32EL;
      EXPECT_EQ(stays(P.read(P.Other)), Handed);
      EXPECT_EQ(stays(P.read(P.Low)), Handed);
      EXPECT_EQ(stays(P.change(P.Low)), Handed);
      EXPECT_FALSE(stays(P.write(P.High)));
      EXPECT_FALSE(stays(P.write(P.Low)));
    }
  }
}

TEST(CallRegisterUnread, ALoopCarriesAPairFromCallToCall) {
  // do f(); while (z); return; where nothing moves what f leaves.
  for (const Arch A : PairMachines) {
    SCOPED_TRACE(getArchName(A));
    const ResultPair P{A};
    const LowFunc F =
        functionOf({{{P.Call, P.Test}, {0, 1}}, {{P.Return}, {}}});
    const auto takes = [&](std::optional<bool> High) {
      return unreadPairResultSites(A, F, [&](const LowOp &) { return High; })
          .empty();
    };
    // Where arguments go into the result registers, the next call may take
    // both words and the return hand them on.
    EXPECT_EQ(takes(std::nullopt), A != Arch::MIPS32EL);
    EXPECT_EQ(takes(true), A != Arch::MIPS32EL);
    EXPECT_FALSE(takes(false));
  }
}

TEST(CallRegisterUnread, ADelaySlotIsRunOnBothWays) {
  // f(); use the low word; bnez $s0, 1f; lw $v1, …; 1: use $v1; return;
  // The operations of the slot stand in front of the branch, those of a
  // likely one, which runs it only on the way there, behind the test.
  constexpr va_t CallAt = 0x1000;
  const ResultPair P{Arch::MIPS32EL};
  const LowOp Slot = P.write(P.High);
  const LowOp Skip =
      operation(NdOp::COND_BR, {}, {NdVar::address(0x1010, 4), P.Other});
  const LowOp Go = operation(NdOp::BRANCH, {}, NdVar::address(0x1010, 4));
  const auto ends = [&](std::vector<LowOp> Branch, uint32_t FirstOfSlot) {
    LowFunc F = functionOf({{{P.Call, P.read(P.Low), P.Test}, {1, 2}},
                            {{P.read(P.High), P.Return}, {}},
                            {{P.read(P.High), P.Return}, {}}});
    LowBlock &Start = F.Blocks.front();
    LowInstructionBoundary &Unit = Start.InstructionBoundaries.back();
    Start.Ops.pop_back();
    for (size_t I = 0; I < Branch.size(); ++I) {
      Branch[I].Addr = Unit.Address + (I == FirstOfSlot ? 4 : 0);
      Start.Ops.push_back(Branch[I]);
    }
    Unit.Size = 8;
    Unit.OpCount = Branch.size();
    Unit.DelaySlot = LowDelaySlot{4, 4, FirstOfSlot, 1};
    return unreadPairResultSites(P.A, F).count(CallAt) != 0;
  };
  EXPECT_TRUE(ends({Slot, Skip}, 0));
  EXPECT_FALSE(ends({Skip, Slot, Go}, 1));
}

TEST(CallRegisterUnread, AConditionalReturnShowsBothWays) {
  // f(); poplt {pc}; the high word is overwritten, or read, further on.
  constexpr va_t CallAt = 0x1000;
  const ResultPair P{Arch::ARM};
  const LowOp Skip =
      operation(NdOp::COND_BR, {}, {NdVar::address(0x100C, 4), P.Other});
  const auto ends = [&](LowOp Next) {
    LowFunc F = functionOf({{{P.Call, P.read(P.Low), P.Return}, {1}},
                            {{Next, P.read(P.High), P.Return}, {}}});
    LowBlock &Start = F.Blocks.front();
    LowInstructionBoundary &Leave = Start.InstructionBoundaries.back();
    Leave.Control = LowInstructionControl::ConditionalReturn;
    Leave.ControlFlags = LowInstructionControlFlag::Conditional;
    Leave.OpCount = 2;
    Start.Ops.insert(Start.Ops.end() - 1, Skip);
    Start.Ops[Start.Ops.size() - 2].Addr = Leave.Address;
    return unreadPairResultSites(P.A, F).count(CallAt) != 0;
  };
  EXPECT_TRUE(ends(P.write(P.High)));
  EXPECT_FALSE(ends(P.write(P.Low)));
}

TEST(CallRegisterUnread, AnEndlessLoopReadsNothing) {
  // f(); keep the low word; then a loop that touches neither register.
  for (const Arch A : PairMachines) {
    SCOPED_TRACE(getArchName(A));
    const ResultPair P{A};
    const std::vector<LowOp> Begin{P.Call, P.read(P.Low), P.write(P.Low)};
    const auto ends = [&](std::vector<int> Succs, std::vector<LowOp> Loop) {
      Loop.push_back(P.Test);
      return !unreadPairResultSites(
                  A, functionOf({{Begin, {1}},
                                 {std::move(Loop), std::move(Succs)},
                                 {{P.Return}, {}}}))
                  .empty();
    };
    EXPECT_TRUE(ends({1, 2}, {}));
    EXPECT_FALSE(ends({1, 2}, {P.read(P.High)}));
    // Nobody knows what a block does that is not there.
    EXPECT_FALSE(ends({1, 3}, {}));
  }
}

TEST(CallRegisterUnread, TheHighWordGoesOnToTheFirstCallItReaches) {
  // The caller's word reaches the first call, unless something overwrites it.
  constexpr va_t First = 0x2000, Second = 0x3000;
  const ResultPair P{Arch::ARM};
  const auto handed = [&](NdVar Target, LowOp Ahead) {
    return callsHandedHighWord(
        P.A, functionOf({{{Ahead}, {1}},
                         {{callOf(Target), callOf(NdVar::address(Second, 4)),
                           P.Return},
                          {}}}));
  };
  const NdVar Direct = NdVar::address(First, 4);
  EXPECT_EQ(handed(Direct, P.read(P.Other)), std::set<va_t>{First});
  EXPECT_EQ(handed(Direct, P.write(P.Low)), std::set<va_t>{First});
  EXPECT_TRUE(handed(Direct, P.write(P.High)).empty());
  EXPECT_TRUE(handed(P.Other, P.read(P.Low)).empty());
}

TEST(CallRegisterUnread, AnAlignmentCheckReadsOnlyItsAddress) {
  // `lw $v1, 0($s0)` after a call: the lift checks the address first.
  const ResultPair P{Arch::MIPS32EL};
  const auto ends = [&](Intrinsic Check, NdVar Address) {
    const LowOp Guard = operation(NdOp::INTRINSIC, {},
                                  {NdVar::cst(static_cast<uint64_t>(Check), 2),
                                   Address, NdVar::cst(4, 8)});
    const LowOp Load = operation(NdOp::LOAD, P.High, P.Other);
    return !unreadPairResultSites(
                P.A,
                functionOf(
                    {{{P.Call, P.read(P.Low), Guard, Load, P.Return}, {}}}))
                .empty();
  };
  EXPECT_TRUE(ends(Intrinsic::RequireAligned, NdVar::reg(OtherRegister, 8)));
  // The high word is the address, or something unknown looks at the registers.
  EXPECT_FALSE(ends(Intrinsic::RequireAligned, NdVar::reg(mipsreg::V1, 8)));
  EXPECT_FALSE(ends(Intrinsic::Cpuid, NdVar::reg(OtherRegister, 8)));
}

TEST(CallRegisterUnread, ArmTailsRequireCompleteUnconditionalOverwrites) {
  LowFunc Caller;
  Caller.Entry = 0x1000;
  LowBlock &Tail = Caller.Blocks.emplace_back();
  Tail.Id = 0;
  Tail.StartAddr = Caller.Entry;
  Tail.Ops = directTailCallOperations(Arch::ARM, 0x1002, 0x2000);
  LowOp Select;
  Select.Opcode = NdOp::SELECT;
  Select.Addr = Caller.Entry;
  Select.Output = NdVar::reg(armreg::R2, 4);
  Select.addInput(NdVar::reg(armreg::ZFLAG, 1));
  Select.addInput(NdVar::reg(armreg::R0, 4));
  Select.addInput(NdVar::reg(armreg::R1, 4));
  Tail.Ops.insert(Tail.Ops.begin(), Select);
  Tail.InstructionBoundaries = {{0x1000, 2, 0, 1, InstructionMode::Thumb},
                                {0x1002, 4, 1, 2, InstructionMode::Thumb,
                                 LowInstructionControl::TailCall}};

  enum Variant {
    Full,
    Partial,
    Conditional,
    EarlyRead,
    Exceptional,
    MissingEdge,
    UnknownJump,
    OtherRoot,
    Truncated,
    AnalysisOnly,
    BadSlice
  };
  for (const auto V :
       {Full, Partial, Conditional, EarlyRead, Exceptional, MissingEdge,
        UnknownJump, OtherRoot, Truncated, AnalysisOnly, BadSlice}) {
    SCOPED_TRACE(V);
    LowFunc Callee;
    Callee.Entry = 0x2000;
    LowBlock &Block = Callee.Blocks.emplace_back();
    Block.StartAddr = Callee.Entry;
    Block.Id = 0;
    Block.InstructionBoundaries = {{0x2000, 2, 0, 1, InstructionMode::Thumb},
                                   {0x2002, 2, 1, 1, InstructionMode::Thumb},
                                   {0x2004, 2, 2, 1, InstructionMode::Thumb,
                                    LowInstructionControl::Return}};
    LowOp Write, Read, Ret;
    Write.Opcode = Read.Opcode = NdOp::COPY;
    Write.Output = NdVar::reg(armreg::R3, V == Partial ? 2 : 4);
    Write.addInput(NdVar::scalar(7, Write.Output.Size));
    Read.Output = NdVar::reg(armreg::R0, 4);
    Read.addInput(NdVar::reg(armreg::R3, 4));
    Ret.Opcode = NdOp::RETURN;
    Ret.addInput(NdVar::reg(armreg::LR, 4));
    if (V == EarlyRead)
      std::swap(Write, Read);
    Write.Addr = 0x2000;
    Read.Addr = 0x2002;
    Ret.Addr = 0x2004;
    Block.Ops = {Write, Read, Ret};
    if (V == Conditional)
      Block.InstructionBoundaries[0].ControlFlags =
          LowInstructionControlFlag::Conditional;
    if (V == Exceptional)
      Block.ExceptionalSuccs.push_back({-1, 0});
    if (V == MissingEdge)
      Block.Succs.push_back(99);
    if (V == UnknownJump)
      Callee.UnsafeIndirectBranchAddresses.insert(0x2002);
    if (V == OtherRoot)
      Callee.ModuleAnalysisRoots.insert(0x2002);
    if (V == Truncated)
      Callee.TruncatedPathAddresses.push_back(0x2006);
    if (V == AnalysisOnly)
      Callee.AnalysisOnly = true;
    if (V == BadSlice)
      Block.InstructionBoundaries.front().OpCount = 8;
    const auto Proof = armUnreadTailArguments(Caller, [&](va_t Target) {
      EXPECT_EQ(Target, Callee.Entry);
      return Callee;
    });
    const auto It = Proof.find(Callee.Entry);
    EXPECT_EQ(It != Proof.end() && (It->second & (GPRFamilyMask{1} << 3)),
              V == Full);
    if (It != Proof.end())
      EXPECT_EQ(It->second & (GPRFamilyMask{1} << 1), 0u);
  }
}

TEST(CallRegisterUnread, ARMHighWordMustDieOnEveryContinuation) {
  enum Variant {
    BothOverwrite,
    PartialWrite,
    GuardedWrite,
    EarlyRead,
    GuardedCall,
    MissingEdge,
    MissingTarget,
    Recursive,
    Forwarded,
    Exceptional
  };
  for (const auto V :
       {BothOverwrite, PartialWrite, GuardedWrite, EarlyRead, GuardedCall,
        MissingEdge, MissingTarget, Recursive, Forwarded, Exceptional}) {
    SCOPED_TRACE(V);
    LowFunc Caller, Callee;
    Caller.Entry = 0x1000;
    Callee.Entry = 0x2000;
    auto Call = [](va_t At, va_t Target) {
      LowOp Op;
      Op.Addr = At;
      Op.Opcode = NdOp::CALL;
      Op.addInput(NdVar::address(Target, 4));
      return Op;
    };
    auto Write = [](va_t At) {
      LowOp Op;
      Op.Addr = At;
      Op.Opcode = NdOp::COPY;
      Op.Output = NdVar::reg(armreg::R1, 4);
      Op.addInput(NdVar::scalar(3, 4));
      return Op;
    };
    auto Return = [](va_t At) {
      LowOp Op;
      Op.Addr = At;
      Op.Opcode = NdOp::RETURN;
      Op.addInput(NdVar::reg(armreg::LR, 4));
      return Op;
    };

    // Both continuations of the first call must overwrite R1. One reads it
    // then, the other reaches another call through a branch.
    Caller.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      Caller.Blocks[I].Id = I;
      Caller.Blocks[I].StartAddr = Caller.Entry + 0x10 * I;
    }
    LowBlock &Start = Caller.Blocks[0];
    LowOp Test;
    Test.Addr = 0x1004;
    Test.Opcode = NdOp::COND_BR;
    Test.addInput(NdVar::address(0x1020, 4));
    Test.addInput(NdVar::reg(armreg::ZFLAG, 1));
    Start.Ops = {Call(0x1000, 0x3000), Test};
    Start.InstructionBoundaries = {
        {0x1000, 4, 0, 1, InstructionMode::Thumb, LowInstructionControl::Call},
        {0x1004, 2, 1, 1, InstructionMode::Thumb, LowInstructionControl::Branch,
         LowInstructionControlFlag::Conditional}};
    Start.Succs = {1, 2};
    if (V == MissingEdge)
      Start.Succs.pop_back();
    LowBlock &Left = Caller.Blocks[1];
    LowOp Read;
    Read.Addr = 0x1012;
    Read.Opcode = NdOp::COPY;
    Read.Output = NdVar::reg(armreg::R2, 4);
    Read.addInput(NdVar::reg(armreg::R1, 4));
    Left.Ops = {Write(0x1010), Read, Return(0x1014)};
    Left.InstructionBoundaries = {{0x1010, 2, 0, 1, InstructionMode::Thumb},
                                  {0x1012, 2, 1, 1, InstructionMode::Thumb},
                                  {0x1014, 2, 2, 1, InstructionMode::Thumb,
                                   LowInstructionControl::Return}};
    if (V == PartialWrite)
      Left.Ops[0].Output.Size = 2;
    if (V == GuardedWrite)
      Left.InstructionBoundaries[0].ControlFlags =
          LowInstructionControlFlag::Conditional;
    LowBlock &Latch = Caller.Blocks[2];
    LowOp Jump;
    Jump.Addr = 0x1020;
    Jump.Opcode = NdOp::BRANCH;
    Jump.addInput(NdVar::address(0x1030, 4));
    Latch.Ops = {Jump};
    Latch.InstructionBoundaries = {{0x1020, 2, 0, 1, InstructionMode::Thumb,
                                    LowInstructionControl::Branch}};
    Latch.Succs = {3};
    LowBlock &Right = Caller.Blocks[3];
    Right.Ops = {Call(0x1030, V == MissingTarget ? 0x4000 : Callee.Entry),
                 Return(0x1034)};
    Right.InstructionBoundaries = {
        {0x1030, 4, 0, 1, InstructionMode::Thumb, LowInstructionControl::Call},
        {0x1034, 2, 1, 1, InstructionMode::Thumb,
         LowInstructionControl::Return}};
    if (V == GuardedCall)
      Right.InstructionBoundaries[0].ControlFlags =
          LowInstructionControlFlag::Conditional;
    LowBlock &Body = Callee.Blocks.emplace_back();
    Body.Id = 0;
    Body.StartAddr = Callee.Entry;
    Body.Ops = {Write(0x2000), Return(0x2004)};
    Body.InstructionBoundaries = {{0x2000, 4, 0, 1, InstructionMode::Thumb},
                                  {0x2004, 2, 1, 1, InstructionMode::Thumb,
                                   LowInstructionControl::Return}};
    if (V == EarlyRead)
      Body.Ops[0].Inputs[0] = NdVar::reg(armreg::R1, 4);
    if (V == Recursive) {
      Body.Ops[0] = Call(0x2000, Callee.Entry);
      Body.InstructionBoundaries[0].Control = LowInstructionControl::Call;
    }
    if (V == Forwarded)
      Body.Ops[0].Output = NdVar::reg(armreg::R0, 4);
    if (V == Exceptional)
      Body.ExceptionalSuccs.push_back({-1, 0});

    std::map<va_t, GPRFamilyMask> Unread;
    addARMHighWordOverwrites(Callee, Unread);
    const auto Sites =
        unreadPairResultSites(Arch::ARM, Caller, [&](const LowOp &Op) {
          const auto It = Unread.find(Op.Inputs[0].Offset);
          return It == Unread.end() || !(It->second & kARMHighWordArgument);
        });
    // A function that only calls itself reads nothing.
    EXPECT_EQ(Sites.count(0x1000), V == BothOverwrite || V == Recursive);
    EXPECT_TRUE(Sites.count(0x1030));

    // A restricted run must find the same first write through a direct
    // target. A body returned for a different entry is not its proof.
    std::map<va_t, GPRFamilyMask> Restricted;
    addARMHighWordOverwrites(Caller, Restricted, [&](va_t) { return Callee; });
    EXPECT_FALSE(Restricted.count(0x3000));
    EXPECT_FALSE(Restricted.count(0x4000));
    EXPECT_EQ(Restricted.count(Callee.Entry),
              V != MissingTarget && V != EarlyRead && V != GuardedCall &&
                  V != Forwarded && V != Exceptional);
  }
}

TEST(CallRegisterUnread, NumberReturnsFollowBlockIdsAndRejectAmbiguousPaths) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  LowFunc Function;
  Function.Entry = 0x1000;
  Function.Blocks.resize(2);
  auto &First = Function.Blocks.front();
  auto &Last = Function.Blocks.back();
  First.Id = 41;
  First.StartAddr = Function.Entry;
  First.Succs = {73};
  Last.Id = 73;
  Last.StartAddr = 0x1008;
  Last.Preds = {41};
  LowOp Load;
  Load.Addr = First.StartAddr;
  Load.Opcode = NdOp::LOAD;
  Load.addInput(NdVar::reg(x86reg::RCX, 8));
  Load.Output = NdVar::reg(x86reg::XMM0, 8);
  LowOp Branch;
  Branch.Addr = First.StartAddr + 4;
  Branch.Opcode = NdOp::BRANCH;
  Branch.addInput(NdVar::address(Last.StartAddr, 8));
  First.Ops = {Load, Branch};
  LowOp Return;
  Return.Addr = Last.StartAddr;
  Return.Opcode = NdOp::RETURN;
  Last.Ops = {Return};
  const auto Scalar = localRegisterEffect(Image, Function);
  EXPECT_TRUE(Scalar.Number.Possible);
  EXPECT_FALSE(Scalar.Number.Entered);
  EXPECT_TRUE(Scalar.Number.From.empty());
  First.Ops.front().Output.Size = 16;
  EXPECT_FALSE(localRegisterEffect(Image, Function).Number.Possible);
  // Neither a missing nor a multiply defined predecessor proves what the
  // return register holds. Do not publish a definite negative result either.
  Last.Preds.push_back(85);
  EXPECT_TRUE(localRegisterEffect(Image, Function).Unknown);
  Last.Preds.pop_back();
  Last.Id = First.Id;
  EXPECT_TRUE(localRegisterEffect(Image, Function).Unknown);
}

TEST(CallRegisterUnread, OnlyForwardedResultsPropagateThroughCycles) {
  std::map<va_t, LocalRegisterEffect> Bodies;
  for (va_t I : {1, 2, 3, 4, 5}) {
    auto &F = Bodies[I];
    F = body({});
    F.Writes = kFPReturnWriteBit | ScratchBit;
    F.Number.Possible = true;
  }
  Bodies[1].Callees = Bodies[1].Number.From = {2};
  Bodies[2].Callees = Bodies[2].Number.From = {1, 3};
  // This call does not forward its callee's result.
  Bodies[4].Callees = {1};
  Bodies[5].Callees = Bodies[5].Number.From = {4};
  for (bool Possible : {false, true}) {
    Bodies[3].Number.Possible = Possible;
    const auto Summary =
        solveCallRegisterEffects(Bodies, kFPReturnWriteBit, kFPReturnWriteBit);
    ASSERT_EQ(Summary.MayWrite.size(), Bodies.size());
    for (const auto &[Entry, Mask] : Summary.MayWrite) {
      SCOPED_TRACE(Entry);
      EXPECT_EQ(bool(Mask & kNumberResultBit), Possible || Entry > 3);
      EXPECT_EQ(Mask & ~kNumberResultBit, kFPReturnWriteBit | ScratchBit);
    }
  }
}

TEST(CallRegisterUnread, CpuidVendorLeafKeepsThePhysicalSubleafObservation) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  constexpr unsigned Family = x86reg::RCX / 8;
  constexpr GPRFamilyMask Bit = GPRFamilyMask{1} << Family;
  for (const auto Leaf :
       {std::optional<unsigned>(0), std::optional<unsigned>(7),
        std::optional<unsigned>()}) {
    LowFunc Function;
    Function.Entry = 0x1000;
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    if (Leaf) {
      LowOp Set;
      Set.Addr = Function.Entry;
      Set.Opcode = NdOp::COPY;
      Set.Output = NdVar::reg(x86reg::RAX, 4);
      Set.addInput(NdVar::scalar(*Leaf, 4));
      Block.Ops.push_back(Set);
    }
    LowOp Query;
    Query.Addr = Function.Entry + 2;
    Query.Opcode = NdOp::INTRINSIC;
    Query.Output = NdVar::reg(x86reg::RAX, 8);
    Query.addInput(NdVar::cst(static_cast<unsigned>(Intrinsic::Cpuid), 2));
    Query.addInput(NdVar::reg(x86reg::RAX, 4));
    Query.addInput(NdVar::reg(x86reg::RCX, 4));
    Block.Ops.push_back(Query);
    LowOp Ret;
    Ret.Opcode = NdOp::RETURN;
    Ret.Addr = Function.Entry + 4;
    Block.Ops.push_back(Ret);
    Function.Blocks.push_back(std::move(Block));
    const auto Effect = localRegisterEffect(Image, Function);
    const auto Summary =
        solveCallRegisterEffects({{Function.Entry, Effect}}, Bit, Bit);
    ASSERT_TRUE(Summary.EntryReads.count(Function.Entry));
    EXPECT_EQ(Summary.EntryReads.at(Function.Entry)[Family],
              Leaf == 0u ? 0u : 4u);
    EXPECT_EQ(Summary.Unread.at(Function.Entry) & Bit, 0u);
  }
}

TEST(CallRegisterUnread, AComplementTransportsOnlyTheDemandedLocalBytes) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  constexpr unsigned Family = x86reg::RDI / 8;
  constexpr auto Bit = GPRFamilyMask{1} << Family;
  for (bool Local : {false, true})
    for (unsigned Mask : {1u, 257u}) {
      SCOPED_TRACE(Local);
      SCOPED_TRACE(Mask);
      LowFunc Function;
      Function.Entry = 0x1000;
      auto &Block = Function.Blocks.emplace_back();
      Block.Id = 0;
      Block.StartAddr = Function.Entry;
      const auto Reg = NdVar::reg(x86reg::RDI, 4);
      if (Local) {
        auto &Write = Block.Ops.emplace_back();
        Write.Opcode = NdOp::COPY;
        Write.Output = NdVar::reg(x86reg::RDI, 1);
        Write.addInput(NdVar::scalar(7, 1));
      }
      auto &Invert = Block.Ops.emplace_back();
      Invert.Opcode = NdOp::INT_NOT;
      Invert.Output = Reg;
      Invert.addInput(Reg);
      auto &And = Block.Ops.emplace_back();
      And.Opcode = NdOp::INT_AND;
      And.Output = Reg;
      And.addInput(Reg);
      And.addInput(NdVar::scalar(Mask, 4));
      Block.Ops.emplace_back().Opcode = NdOp::RETURN;
      const auto Summary = solveCallRegisterEffects(
          {{Function.Entry, localRegisterEffect(Image, Function)}}, Bit, Bit);
      ASSERT_TRUE(Summary.EntryReads.count(Function.Entry));
      EXPECT_EQ(Summary.EntryReads.at(Function.Entry)[Family],
                Local && Mask == 1 ? 0u : 4u);
    }
}

TEST(CallRegisterUnread, ReadsBeforeWritesAndIncompleteBodiesStayObserved) {
  RegisterStep Write, Read;
  Write.Kills = ScratchBit;
  Read.Reads[Scratch] = 8;
  for (unsigned Mode = 0; Mode != 9; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Effect = body({Write, Read});
    if (Mode == 1)
      Effect = body({Read, Write});
    if (Mode == 2) {
      Effect.Blocks[0].Steps[0].Kills = 0;
      Effect.Blocks[0].Steps[0].LowWrites[Scratch] = 1;
    }
    if (Mode == 3)
      Effect.Incomplete = true;
    if (Mode == 4)
      Effect.Unknown = true;
    if (Mode == 5)
      Effect.VariadicFrom = 0;
    if (Mode == 6)
      Effect.Blocks.clear();
    if (Mode == 7)
      Effect.Blocks[0].Succs = {3};
    if (Mode == 8)
      Effect.UnknownObservers = true;
    EXPECT_EQ(unread(proveUnreadCallRegisters({{0x1000, &Effect}}), 0x1000),
              Mode == 0);
  }
}

TEST(CallRegisterUnread, ImplicitReturnAndStackChannelsSupplyNoProof) {
  auto Effect = body({});
  const auto Proof = proveUnreadCallRegisters({{0x1000, &Effect}});
  const auto &TRI = getTargetRegInfo(Arch::X64);
  for (uint64_t Register :
       {TRI.StackPointer, TRI.IntReturnReg, TRI.IntReturnReg2})
    if (const auto Family = gprFamilyOf(Arch::X64, Register))
      EXPECT_EQ(Proof.at(0x1000) & (GPRFamilyMask{1} << *Family), 0u);
}

TEST(CallRegisterUnread, SuccessorsUseIDsAndLocalBranchesUseAddresses) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  LowFunc F;
  F.Entry = 0x1000;
  F.Blocks.resize(3);
  auto &Entry = F.Blocks[0];
  // The third block is earlier in memory than the second.
  Entry.StartAddr = F.Entry;
  F.Blocks[1].StartAddr = 0x1020;
  F.Blocks[2].StartAddr = 0x1010;
  LowOp Branch;
  Branch.Opcode = NdOp::BRANCH;
  Branch.Addr = F.Entry;
  Branch.addInput(NdVar::address(0x1010, 8));
  Entry.Ops.push_back(Branch);
  for (unsigned I : {1u, 2u}) {
    auto &Op = F.Blocks[I].Ops.emplace_back();
    Op.Opcode = NdOp::RETURN;
    Op.Addr = F.Blocks[I].StartAddr;
  }
  for (bool Sparse : {false, true}) {
    SCOPED_TRACE(Sparse);
    Entry.Id = 0;
    F.Blocks[1].Id = Sparse ? std::numeric_limits<int>::max() : 1;
    F.Blocks[2].Id = Sparse ? std::numeric_limits<int>::min() : 2;
    Entry.Succs = {F.Blocks[2].Id};
    const auto Effect = localRegisterEffect(Image, F);
    ASSERT_EQ(Effect.Blocks.size(), 3u);
    EXPECT_EQ(Effect.Blocks.front().Succs, std::vector<size_t>{2});
    EXPECT_TRUE(Effect.Callees.empty());
    EXPECT_FALSE(Effect.BodyUnknown);
    EXPECT_FALSE(Effect.UnknownObservers);
  }
  F.Blocks[1].Id = F.Blocks[2].Id;
  const auto Repeated = localRegisterEffect(Image, F);
  EXPECT_TRUE(Repeated.BodyUnknown);
  EXPECT_TRUE(Repeated.UnknownObservers);
  ASSERT_EQ(Repeated.Blocks.size(), 3u);
  EXPECT_EQ(Repeated.Blocks.front().Succs, std::vector<size_t>{2});

  // An unknown ID is not the entry block, and an external branch
  // still contributes its callee even with an incomplete edge list.
  F.Blocks[1].Id = 1;
  F.Blocks[2].Id = 2;
  Entry.Succs = {-1};
  Entry.Ops.front().Inputs[0] = NdVar::address(0x2000, 8);
  const auto Missing = localRegisterEffect(Image, F);
  EXPECT_TRUE(Missing.BodyUnknown);
  EXPECT_TRUE(Missing.UnknownObservers);
  ASSERT_EQ(Missing.Blocks.size(), 3u);
  EXPECT_TRUE(Missing.Blocks.front().Succs.empty());
  EXPECT_TRUE(Missing.Callees.contains(0x2000));
}

TEST(CallRegisterUnread, BodyProjectionRetainsUnmodeledEntryObservers) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  for (unsigned Mode = 0; Mode != 4; ++Mode) {
    SCOPED_TRACE(Mode);
    LowFunc Function;
    Function.Entry = 0x1000;
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = Function.Entry;
    LowOp Return;
    Return.Opcode = NdOp::RETURN;
    Block.Ops.push_back(Return);
    Function.Blocks.push_back(Block);
    if (Mode == 1)
      Function.ModuleAnalysisRoots.insert(0x1001);
    if (Mode == 2)
      Function.Blocks[0].ExceptionalSuccs.push_back({-1, 0});
    if (Mode == 3)
      Function.Blocks[0].Succs.push_back(7);
    const auto Effect = localRegisterEffect(Image, Function);
    EXPECT_EQ(Effect.UnknownObservers, Mode != 0);
    EXPECT_EQ(unread(proveUnreadCallRegisters({{0x1000, &Effect}}), 0x1000),
              Mode == 0);
  }
}

TEST(CallRegisterUnread, OpaqueCallsDoNotAcquireAnInputContractFromHints) {
  RegisterStep Call, Write;
  Call.UnknownCall = true;
  Call.Exits = true;
  Write.Kills = ScratchBit;
  auto Leaf = body({});
  for (unsigned Mode = 0; Mode != 6; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Effect = body({Call});
    if (Mode == 0)
      Effect.Blocks[0].Steps.insert(Effect.Blocks[0].Steps.begin(), Write);
    if (Mode == 2)
      Effect.Blocks[0].Steps[0].ArgumentsFrom = 0x2000;
    if (Mode == 3) {
      Effect.Blocks[0].Steps[0].UnknownCall = false;
      Effect.Blocks[0].Steps[0].FixedArguments = GPRReadWidths{};
    }
    if (Mode == 4)
      Effect.Blocks[0].Steps[0].Kills = ScratchBit;
    if (Mode == 5) {
      Effect.Blocks[0].Steps[0].UnknownCall = false;
      Effect.Blocks[0].Steps[0].UnknownTailCall = true;
    }
    EXPECT_EQ(
        unread(proveUnreadCallRegisters({{0x1000, &Effect}, {0x2000, &Leaf}}),
               0x1000),
        Mode == 0);
  }
}

TEST(CallRegisterUnread, NestedMayWritesCannotKillLaterInputObservations) {
  RegisterStep Write, Call, Read;
  Write.Kills = ScratchBit;
  Call.Callee = 0x2000;
  Read.Reads[Scratch] = 8;
  auto Callee = body({});
  Callee.Writes = ScratchBit;
  Callee.Blocks[0].Succs = {1, 2};
  Callee.Blocks.push_back({{Write}, {}});
  Callee.Blocks.push_back({{}, {}});
  auto Caller = body({Call, Read});
  Caller.Callees.insert(Call.Callee);
  const auto Summaries = solveCallRegisterEffects(
      {{0x1000, Caller}, {0x2000, Callee}}, ScratchBit, ScratchBit);
  ASSERT_EQ(Summaries.EntryReads.at(0x1000)[Scratch], 0);
  EXPECT_FALSE(unread(Summaries.Unread, 0x1000));
  EXPECT_TRUE(unread(Summaries.Unread, 0x2000));
}

TEST(CallRegisterUnread, ExactEntryWritesSatisfyLaterCallerReads) {
  RegisterStep Write, Call, Read;
  Write.Kills = ScratchBit;
  Read.Reads[Scratch] = 8;
  Call.Callee = 0x2000;
  for (unsigned Mode = 0; Mode < 7; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Callee = body({Write});
    if (Mode == 1)
      Callee.Blocks[0].Steps = {Read, Write};
    if (Mode == 2) {
      Callee.Blocks[0].Steps[0].Kills = 0;
      Callee.Blocks[0].Steps[0].LowWrites[Scratch] = 1;
    }
    if (Mode == 3)
      Callee.Incomplete = true;
    if (Mode == 4)
      Callee.UnknownObservers = true;
    if (Mode == 5) {
      RegisterStep Unknown;
      Unknown.UnknownCall = true;
      Callee.Blocks[0].Steps = {Unknown, Write};
    }
    if (Mode == 6) {
      Callee.Blocks[0].Steps.clear();
      Callee.Writes = ScratchBit;
    }
    auto Caller = body({Call, Read});
    EXPECT_EQ(
        unread(proveUnreadCallRegisters({{0x1000, &Caller}, {0x2000, &Callee}}),
               0x1000),
        Mode == 0);
  }
}

TEST(CallRegisterUnread, ReturnFamiliesNeedAnExplicitEntryOverwrite) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  for (auto Register : {TRI.IntReturnReg, TRI.IntReturnReg2}) {
    const auto Family = gprFamilyOf(Arch::X64, Register);
    ASSERT_TRUE(Family);
    const auto Bit = GPRFamilyMask{1} << *Family;
    RegisterStep Write, Read;
    Write.Kills = Bit;
    Read.Reads[*Family] = 8;
    for (unsigned Mode = 0; Mode < 3; ++Mode) {
      auto F = body(Mode == 0   ? std::vector<RegisterStep>{}
                    : Mode == 1 ? std::vector<RegisterStep>{Write}
                                : std::vector<RegisterStep>{Read, Write});
      const auto Proof = proveUnreadCallRegisters({{0x1000, &F}});
      const auto At = Proof.find(0x1000);
      const bool Proved = At != Proof.end() && (At->second & Bit);
      EXPECT_EQ(Proved, Mode == 1);
    }
  }
}

TEST(CallRegisterUnread, NestedEntryWritesDoNotDependOnPrototypeArity) {
  RegisterStep Setup, Call, Opaque;
  Setup.Kills = (GPRFamilyMask{1} << 1) | (GPRFamilyMask{1} << 2);
  Call.Callee = 0x2000;
  Opaque.FixedArguments = GPRReadWidths{};
  auto Caller = body({Setup, Call, Opaque});
  RegisterStep NestedSetup;
  NestedSetup.Kills = (GPRFamilyMask{1} << 8) | (GPRFamilyMask{1} << 9);
  auto Callee = body({NestedSetup, Opaque});
  const auto Proof =
      proveUnreadCallRegisters({{0x1000, &Caller}, {0x2000, &Callee}});
  ASSERT_TRUE(Proof.count(0x1000));
  for (unsigned Family : {1u, 2u, 8u, 9u})
    EXPECT_NE(Proof.at(0x1000) & (GPRFamilyMask{1} << Family), 0u);
}

TEST(CallRegisterUnread, EveryBypassAndLoopRetainsItsIncomingObservation) {
  RegisterStep Write, Read;
  Write.Kills = ScratchBit;
  Read.Reads[Scratch] = 8;
  for (bool Bypass : {false, true}) {
    auto Effect = body({});
    Effect.Blocks[0].Succs = {1, 2};
    Effect.Blocks.push_back({{Write}, {3}});
    Effect.Blocks.push_back({Bypass ? std::vector<RegisterStep>{}
                                    : std::vector<RegisterStep>{Write},
                             {3}});
    Effect.Blocks.push_back({{Read}, {3}});
    EXPECT_EQ(unread(proveUnreadCallRegisters({{0x1000, &Effect}}), 0x1000),
              !Bypass);
  }
}

TEST(CallRegisterUnread, RecursiveSummariesConvergeInBothAddressOrders) {
  for (bool Reverse : {false, true}) {
    const va_t First = Reverse ? 0x2000 : 0x1000;
    const va_t Second = Reverse ? 0x1000 : 0x2000;
    RegisterStep ToFirst, ToSecond, Read;
    ToFirst.Callee = First;
    ToSecond.Callee = Second;
    Read.Reads[Scratch] = 8;
    auto A = body({ToSecond});
    auto B = body({Read, ToFirst});
    auto Proof = proveUnreadCallRegisters({{First, &A}, {Second, &B}});
    EXPECT_FALSE(unread(Proof, First));
    EXPECT_FALSE(unread(Proof, Second));
    B.Blocks[0].Steps.erase(B.Blocks[0].Steps.begin());
    Proof = proveUnreadCallRegisters({{First, &A}, {Second, &B}});
    EXPECT_TRUE(unread(Proof, First));
    EXPECT_TRUE(unread(Proof, Second));
  }
}

TEST(CallRegisterUnread, ReversedBlockOrderRetainsAReachableRead) {
  auto Effect = body({});
  Effect.Blocks.resize(2048);
  Effect.Blocks[0].Succs = {Effect.Blocks.size() - 1};
  RegisterStep Read;
  Read.Reads[Scratch] = 8;
  Effect.Blocks[1].Steps = {Read};
  for (size_t B = 2; B < Effect.Blocks.size(); ++B)
    Effect.Blocks[B].Succs = {B - 1};
  const auto Proof = proveUnreadCallRegisters({{0x1000, &Effect}});
  ASSERT_EQ(Proof.size(), 1u);
  EXPECT_FALSE(unread(Proof, 0x1000));
}

TEST(CallRegisterUnread, ExhaustionPublishesNoPartialProofAndDoesNotPersist) {
  auto Effect = body({});
  Effect.Blocks[0].Succs.resize(limits::ir::kCallRegisterUnreadWork, 0);
  EXPECT_TRUE(proveUnreadCallRegisters({{0x1000, &Effect}}).empty());
  Effect = body({});
  EXPECT_TRUE(unread(proveUnreadCallRegisters({{0x1000, &Effect}}), 0x1000));
}

TEST(CallRegisterUnread, EachCallSiteObservesOnlySurvivingEntryFamilies) {
  constexpr unsigned Other = 9;
  constexpr auto OtherBit = GPRFamilyMask{1} << Other;
  RegisterStep KillScratch, KillOther, Call, Observe;
  KillScratch.Kills = ScratchBit;
  KillOther.Kills = OtherBit;
  Call.Callee = 0x2000;
  Observe.Reads[Scratch] = Observe.Reads[Other] = 8;
  auto Callee = body({Observe});
  auto Caller = body({});
  Caller.Blocks[0].Succs = {1, 2};
  Caller.Blocks.push_back({{KillScratch, Call}, {}});
  Caller.Blocks.push_back({{KillOther, Call}, {}});
  const LocalRegisterEffectRefs Bodies{{0x1000, &Caller}, {0x2000, &Callee}};
  EXPECT_EQ(proveUnreadCallRegisters(Bodies).at(0x1000) &
                (ScratchBit | OtherBit),
            0u);
  Caller.Blocks[0].Steps.push_back(KillScratch);
  EXPECT_EQ(proveUnreadCallRegisters(Bodies).at(0x1000) &
                (ScratchBit | OtherBit),
            ScratchBit);
}
TEST(CallRegisterUnread, APushedArgumentIsReadWhereACallMayReadItsSlot) {
  // A function pushes the scratch register to a slot a call would see as
  // its argument at position 7 (RegisterStep::SlotRead).  It reads the
  // register where the call's routine reads that far, has no count, is
  // unknown, or is a variadic import, whose count is only its fixed prefix.
  constexpr va_t Function = 0x1000, Callee = 0x3000;
  enum Case { Short, Long, Uncounted, Variadic, Unknown };
  for (const Case C : {Short, Long, Uncounted, Variadic, Unknown}) {
    SCOPED_TRACE(static_cast<int>(C));
    RegisterStep Push;
    Push.SlotRead = 0;
    auto Effect = body({Push});
    StackSlotArgumentRead Read;
    Read.Family = Scratch;
    Read.Width = 8;
    Read.Observers = {{C == Unknown ? InvalidVA : Callee, 7}};
    Effect.SlotReads.push_back(Read);
    std::map<va_t, int> Counts;
    if (C != Uncounted)
      Counts[Callee] = C == Long ? 8 : 7;
    std::set<va_t> VariadicImports;
    if (C == Variadic)
      VariadicImports.insert(Callee);
    const auto Summaries =
        solveCallRegisterEffects({{Function, Effect}}, ScratchBit, ScratchBit,
                                 {}, {}, Counts, VariadicImports);
    EXPECT_EQ(Summaries.EntryReads.at(Function)[Scratch], C == Short ? 0 : 8);
  }
}

TEST(CallRegisterUnread, ARegisterRestoredForATailCallNeedsAnUnreadProof) {
  constexpr va_t Caller = 0x1000, Callee = 0x2000;
  constexpr unsigned Restored = x86reg::RCX / 8;
  RegisterStep Push, Pop, Tail;
  Push.SlotRead = 0;
  Pop.Kills = GPRFamilyMask{1} << Restored;
  Tail.Callee = Callee;
  Tail.TailCallee = true;
  auto Source = body({Push, Pop, Tail});
  auto &Read = Source.SlotReads.emplace_back();
  Read.Family = Scratch;
  Read.Width = 8;
  Read.Observers = {{Callee, 0, Restored}};

  enum Case { Unused, Byte, Opaque, Fixed, Missing, Variadic, Dispatcher };
  for (Case C : {Unused, Byte, Opaque, Fixed, Missing, Variadic, Dispatcher}) {
    SCOPED_TRACE(static_cast<int>(C));
    RegisterStep Use;
    if (C == Byte)
      Use.Reads[Restored] = 1;
    auto Target = body({Use});
    Target.UnknownObservers = C == Opaque;
    LocalRegisterEffectRefs Bodies{{Caller, &Source}};
    if (C != Missing)
      Bodies[Callee] = &Target;
    std::map<va_t, GPRReadWidths> Prototypes;
    if (C == Fixed || C == Missing)
      Prototypes[Callee][Restored] = C == Fixed ? 4 : 0;
    std::set<va_t> Dispatch, Open;
    if (C == Dispatcher)
      Dispatch.insert(Callee);
    if (C == Variadic)
      Open.insert(Callee);
    const auto Result = solveCallRegisterEffects(
        Bodies, ScratchBit, ScratchBit, Dispatch, Prototypes, {}, Open);
    ASSERT_TRUE(Result.EntryReads.count(Caller));
    EXPECT_EQ(Result.EntryReads.at(Caller)[Scratch], C == Unused ? 0 : 8);
    // Argument inference cannot erase the physical read used by other proofs.
    EXPECT_FALSE(unread(Result.Unread, Caller));
  }
}

TEST(CallRegisterUnread, RestoredSlotsUseCurrentEvidenceInRetainedReads) {
  constexpr va_t Caller = 0x1000, Callee = 0x2000;
  constexpr unsigned Restored = x86reg::RCX / 8;
  RegisterStep Save, Restore, Tail;
  Save.SlotRead = 0;
  Restore.Kills = GPRFamilyMask{1} << Restored;
  Tail.Callee = Callee;
  Tail.TailCallee = true;
  auto Source =
      std::make_shared<LocalRegisterEffect>(body({Save, Restore, Tail}));
  Source->Callees.insert(Callee);
  auto &Slot = Source->SlotReads.emplace_back();
  Slot.Family = Scratch;
  Slot.Width = 8;
  Slot.Observers = {{Callee, 0, Restored}};

  // Revisit the same caller with a different proof at its destination.
  // The intermediate solve can omit published stack bounds but still
  // needs the unread proof for restored arguments.
  enum Case { Unused, Byte, Opaque, Variadic };
  RetainedCallReads Previous;
  for (Case C : {Unused, Byte, Unused, Opaque, Variadic, Unused}) {
    SCOPED_TRACE(static_cast<int>(C));
    RegisterStep Use;
    if (C == Byte)
      Use.Reads[Restored] = 1;
    auto Target = std::make_shared<LocalRegisterEffect>(body({Use}));
    Target->UnknownObservers = C == Opaque;
    if (C == Variadic)
      Target->VariadicFrom = 0;
    LocalRegisterEffectRefs Refs{{Caller, Source.get()},
                                 {Callee, Target.get()}};
    RetainedCallReads Next;
    Next.Entries[Caller].Owner = Source;
    Next.Entries[Callee].Owner = Target;
    const auto Kept =
        solveRetainingCallReads(Refs, ScratchBit, ScratchBit, &Previous, Next,
                                CallRegisterOutput::ReadsAndWrites);
    const auto Fresh = solveCallRegisterEffects(Refs, ScratchBit, ScratchBit);
    EXPECT_EQ(Kept.EntryReads, Fresh.EntryReads);
    ASSERT_TRUE(Kept.EntryReads.contains(Caller));
    EXPECT_EQ(Kept.EntryReads.at(Caller)[Scratch], C == Unused ? 0 : 8);
    Previous = std::move(Next);
  }
}

TEST(CallRegisterUnread, ALocalByteCanEscapeThroughAnEarlierBlock) {
  constexpr unsigned Dest = x86reg::RBX / 8;
  constexpr auto Bit = GPRFamilyMask{1} << Dest;
  RegisterStep Copy, Overwrite;
  Copy.Reads[Scratch] = 8;
  Copy.Kills = Bit;
  Copy.LocalByte = RegisterStep::ByteTransfer{Scratch, Dest};
  Overwrite.Kills = Bit;
  // Block 2 can return through block 1, which has not been visited yet
  // on the first backward sweep. No explicit read names the saved family.
  for (bool Killed : {false, true}) {
    LocalRegisterEffect Effect;
    Effect.ByteTransferTargets = Bit;
    Effect.Blocks = {
        {{Copy}, {2}}, {{Killed ? Overwrite : RegisterStep{}}, {}}, {{}, {1}}};
    const auto Result =
        solveCallRegisterEffects({{0x1000, Effect}}, ScratchBit, ScratchBit);
    ASSERT_TRUE(Result.EntryReads.contains(0x1000));
    EXPECT_EQ(Result.EntryReads.at(0x1000)[Scratch], Killed ? 0 : 8);
  }
}

TEST(CallRegisterUnread, RejectedNumbersFollowOnlyReturnedValuesInACycle) {
  constexpr va_t Outer = 0x1000, Inner = 0x2000, Source = 0x3000;
  auto A = body({}), B = body({}), C = body({});
  A.Number.Possible = B.Number.Possible = true;
  A.Callees = A.Number.From = {Inner};
  B.Callees = {Outer, Source};
  C.Writes = kFPReturnWriteBit;
  C.Number.Possible = false;
  for (bool Returned : {true, false}) {
    B.Number.From = {Outer};
    if (Returned)
      B.Number.From.insert(Source);
    const LocalRegisterEffectRefs Refs{{Outer, &A}, {Inner, &B}, {Source, &C}};
    const auto Result = solveCallRegisterEffects(Refs, ScratchBit, ScratchBit);
    for (va_t Entry : {Outer, Inner, Source}) {
      ASSERT_TRUE(Result.MayWrite.contains(Entry));
      auto Writes = Result.MayWrite.at(Entry);
      EXPECT_TRUE(Writes & kFPReturnWriteBit);
      EXPECT_EQ(bool(Writes & kNumberResultBit), !Returned && Entry != Source);
    }
  }
}

TEST(CallRegisterUnread, AStatedParameterNobodyReadsIsNoReadOfTheCaller) {
  // Debug information states two parameters of the callee, which reads the
  // first and leaves the second alone, or passes both on to code nothing
  // describes.  The callee takes both.  A caller that sets neither passes on
  // what it was entered with only in the registers the callee may read, and
  // the callee's type says that its result is not in the second one.
  constexpr va_t Caller = 0x1000, Callee = 0x2000;
  constexpr unsigned First = x86reg::RCX / 8, Second = x86reg::RDX / 8;
  constexpr auto SecondBit = GPRFamilyMask{1} << Second;
  constexpr auto Arguments = (GPRFamilyMask{1} << First) | SecondBit;
  for (const bool PassesOn : {false, true}) {
    SCOPED_TRACE(PassesOn);
    RegisterStep Read, Call;
    Read.Reads[First] = 8;
    Read.UnknownCall = PassesOn;
    Call.Callee = Callee;
    const auto Passes = body({Call}), Takes = body({Read});
    const LocalRegisterEffectRefs Bodies{{Caller, &Passes}, {Callee, &Takes}};
    StatedCallRegisters Stated;
    Stated.Parameters[First] = 8;
    Stated.Parameters[Second] = 4;
    Stated.Results[x86reg::RAX / 8] = 8;

    const auto Alone = solveCallRegisterEffects(Bodies, Arguments, Arguments);
    EXPECT_EQ(Alone.EntryReads.at(Callee)[Second], 0u);
    EXPECT_FALSE(Alone.Unread.count(Callee) &&
                 (Alone.Unread.at(Callee) & SecondBit));

    const auto Known = solveCallRegisterEffects(
        Bodies, Arguments, Arguments, {}, {}, {}, {}, {{Callee, Stated}});
    EXPECT_EQ(Known.EntryReads.at(Callee), Stated.Parameters);
    EXPECT_EQ(Known.EntryReads.at(Caller)[First], 8u);
    EXPECT_EQ(Known.EntryReads.at(Caller)[Second], PassesOn ? 4u : 0u);
    EXPECT_EQ(Known.Unread.count(Callee) &&
                  (Known.Unread.at(Callee) & SecondBit),
              !PassesOn);
    // The first result register may still hand a value back.
    EXPECT_FALSE(
        Known.Unread.count(Callee) &&
        (Known.Unread.at(Callee) & (GPRFamilyMask{1} << (x86reg::RAX / 8))));

    // A documented prototype decides alone.
    GPRReadWidths Fixed{};
    Fixed[First] = 8;
    const auto Documented =
        solveCallRegisterEffects(Bodies, Arguments, Arguments, {},
                                 {{Callee, Fixed}}, {}, {}, {{Callee, Stated}});
    EXPECT_EQ(Documented.EntryReads.at(Callee), Fixed);
    EXPECT_EQ(Documented.EntryReads.at(Caller)[Second], 0u);
  }
}

TEST(CallRegisterUnread, AStatedTypeSaysWhatALastJumpHandsOn) {
  // The callee reads one register and leaves through a pointer.  Its code does
  // not tell what the routine there reads, so nothing is known of its other
  // registers but by its type: that names a second one, and no third.
  constexpr va_t Caller = 0x1000, Callee = 0x2000;
  constexpr unsigned First = x86reg::RCX / 8, Second = x86reg::RDX / 8,
                     Third = x86reg::R8 / 8;
  constexpr auto Arguments = (GPRFamilyMask{1} << First) |
                             (GPRFamilyMask{1} << Second) |
                             (GPRFamilyMask{1} << Third);
  RegisterStep Read, Jump, Call;
  Read.Reads[First] = 8;
  Jump.UnknownTailCall = true;
  Call.Callee = Callee;
  auto Leaves = body({Read, Jump});
  Leaves.UnknownEntryReads = true;
  const auto Passes = body({Call});
  const LocalRegisterEffectRefs Bodies{{Caller, &Passes}, {Callee, &Leaves}};

  const auto Alone = solveCallRegisterEffects(Bodies, Arguments, Arguments);
  EXPECT_FALSE(Alone.EntryReads.count(Callee));

  StatedCallRegisters Stated;
  Stated.Parameters[First] = 8;
  Stated.Parameters[Second] = 4;
  const auto Known = solveCallRegisterEffects(Bodies, Arguments, Arguments, {},
                                              {}, {}, {}, {{Callee, Stated}});
  ASSERT_TRUE(Known.EntryReads.count(Callee));
  EXPECT_EQ(Known.EntryReads.at(Callee), Stated.Parameters);
  EXPECT_EQ(Known.EntryReads.at(Caller), Stated.Parameters);
}

TEST(CallRegisterUnread, TailCyclesRespectSeparateStackAndRegisterContracts) {
  // A and B tail-call each other. B can also enter a fixed import or a
  // function-pointer variable's target. The target has a register type but
  // may read an unbounded stack. The wrapper has a fixed stack contract.
  constexpr va_t Wrapper = 0x1000, A = 0x2000, B = 0x3000, Target = 0x4000,
                 Import = 0x5000;
  RegisterStep ToA, ToB, Pointer, Stub;
  ToA.TailCallee = ToB.TailCallee = true;
  ToA.Callee = A;
  ToB.Callee = B;
  Pointer.UnknownTailCall = true;
  Pointer.ArgumentsFrom = Target;
  Stub.UnknownTailCall = true;
  Stub.ImportCallee = Import;
  auto Fixed = body({ToA}), Left = body({ToB}), Right = body({}),
       Last = body({});
  Right.Blocks = {{{}, {1, 2, 3}}, {{ToA}, {}}, {{Pointer}, {}}, {{Stub}, {}}};
  Fixed.StackTailCallees = {A};
  Left.StackTailCallees = {B};
  Left.StackArgs = 8;
  Right.StackTailCallees = {A, Import, Target};
  Last.UnknownStackReads = Last.UnknownEntryReads = true;
  const LocalRegisterEffectRefs Bodies{
      {Wrapper, &Fixed}, {A, &Left}, {B, &Right}, {Target, &Last}};
  GPRReadWidths Widths{};
  Widths[Scratch] = 8;
  const auto Registers = solveCallRegisterEffects(
      Bodies, ScratchBit, ScratchBit, {}, {{Target, Widths}, {Import, {}}},
      {{Wrapper, 7}, {Import, 10}});
  const auto Stack = solveCallRegisterEffects(
      Bodies, ScratchBit, ScratchBit, {}, {{Import, {}}},
      {{Wrapper, 7}, {Target, 9}, {Import, 10}});
  EXPECT_EQ(Registers.EntryStackArgs.at(Wrapper), 7);
  EXPECT_EQ(Stack.EntryStackArgs.at(Wrapper), 7);
  for (va_t Entry : {A, B}) {
    EXPECT_FALSE(Registers.EntryStackArgs.count(Entry));
    EXPECT_EQ(Registers.EntryReads.at(Entry)[Scratch], 8);
    EXPECT_EQ(Stack.EntryStackArgs.at(Entry), 10);
    EXPECT_FALSE(Stack.EntryReads.count(Entry));
  }
  EXPECT_FALSE(Stack.EntryReads.count(Wrapper));
}

TEST(CallRegisterUnread, AStatedVariadicFunctionNamesItsFixedParameters) {
  // The callee's code looks as if it took three arguments and variable ones
  // after them, and its type names two.  What it reads past those is what a
  // caller chose to pass: its reads ask no caller for a third register, and
  // do not say how much of the stack a call passes.
  constexpr va_t Callee = 0x2000;
  constexpr unsigned First = x86reg::RCX / 8, Second = x86reg::RDX / 8,
                     Third = x86reg::R8 / 8;
  constexpr auto ThirdBit = GPRFamilyMask{1} << Third;
  constexpr auto Arguments =
      (GPRFamilyMask{1} << First) | (GPRFamilyMask{1} << Second) | ThirdBit;
  RegisterStep Read;
  Read.Reads[First] = Read.Reads[Second] = Read.Reads[Third] = 8;
  auto Takes = body({Read});
  Takes.VariadicFrom = 3;
  Takes.StackArgs = 2;
  const LocalRegisterEffectRefs Bodies{{Callee, &Takes}};

  const auto Alone = solveCallRegisterEffects(Bodies, Arguments, Arguments);
  EXPECT_EQ(Alone.VariadicFrom.at(Callee), 3);
  EXPECT_EQ(Alone.EntryReads.at(Callee)[Third], 8u);
  EXPECT_EQ(Alone.EntryStackArgs.at(Callee), 2);

  StatedCallRegisters Stated;
  Stated.Parameters[First] = Stated.Parameters[Second] = 8;
  Stated.VariadicFrom = 2;
  Stated.Variable = ThirdBit;
  const auto Known = solveCallRegisterEffects(Bodies, Arguments, Arguments, {},
                                              {}, {}, {}, {{Callee, Stated}});
  EXPECT_EQ(Known.VariadicFrom.at(Callee), 2);
  EXPECT_EQ(Known.EntryReads.at(Callee), Stated.Parameters);
  EXPECT_FALSE(Known.EntryStackArgs.count(Callee));

  // One stated without variable arguments has none, whatever its code does.
  Stated.VariadicFrom = -1;
  Stated.Variable = 0;
  const auto Fixed = solveCallRegisterEffects(Bodies, Arguments, Arguments, {},
                                              {}, {}, {}, {{Callee, Stated}});
  EXPECT_FALSE(Fixed.VariadicFrom.count(Callee));
}

TEST(CallRegisterUnread, ADeclarationOnlySuppliesWordsThatReachTheThunk) {
  constexpr va_t Caller = 0x1000, Thunk = 0x2000;
  static constexpr uint64_t Args[] = {x86reg::RCX, x86reg::RDX, x86reg::R8,
                                      x86reg::R9};
  const auto Family = [](unsigned I) {
    return *gprFamilyOf(Arch::X64, Args[I]);
  };
  GPRFamilyMask Volatile = 0;
  GPRReadWidths Words{};
  for (unsigned I = 0; I < 4; ++I) {
    Volatile |= GPRFamilyMask{1} << Family(I);
    Words[Family(I)] = 8;
  }
  RegisterStep Target, Select, Call;
  Target.Reads[Family(0)] = 8;
  Select.Kills = GPRFamilyMask{1} << Family(0);
  Call.Callee = Thunk;
  LocalRegisterEffect Forwarder = body({Target});
  Forwarder.ForwardsArguments = true;
  LocalRegisterEffect Relay = body({Select, Call});
  const LocalRegisterEffectRefs Inputs = {{Caller, &Relay},
                                          {Thunk, &Forwarder}};
  std::map<va_t, StatedCallRegisters> Stated;
  std::map<va_t, GPRReadWidths> Fixed;
  const auto Reads = [&](bool Positional = true) {
    return forwarderEntryReads(Inputs, Arch::X64, Args, Volatile, {},
                               Positional, Fixed, Stated)
        .at(Thunk);
  };
  EXPECT_EQ(Reads(), Target.Reads);
  Stated[Caller].Parameters = Words;
  EXPECT_EQ(Reads(), Words);
  EXPECT_EQ(Reads(false), Target.Reads);
  // A narrow parameter, a floating parameter or a variadic suffix cannot
  // witness a whole untouched integer word or bridge a gap to later words.
  Stated[Caller].Parameters[Family(1)] = 4;
  EXPECT_EQ(Reads(), Target.Reads);
  Stated[Caller].Parameters[Family(1)] = 0;
  Stated[Caller].Parameters[kX64VectorFamilyBase + 1] = 8;
  EXPECT_EQ(Reads(), Target.Reads);
  Stated[Caller].Parameters = Words;
  Stated[Caller].VariadicFrom = 1;
  EXPECT_EQ(Reads(), Target.Reads);
  Stated.clear();
  Fixed.emplace(Caller, Words);
  EXPECT_EQ(Reads(), Words);
  RegisterStep Earlier;
  Earlier.UnknownCall = true;
  Relay.Blocks = {{{}, {1, 2}}, {{Earlier}, {2}}, {{Select, Call}, {}}};
  EXPECT_EQ(Reads(), Target.Reads);
  Relay.Blocks[1].Steps.clear();
  EXPECT_EQ(Reads(), Words);
  Relay.Incomplete = true;
  EXPECT_TRUE(forwarderEntryReads(Inputs, Arch::X64, Args, Volatile, {}, true,
                                  Fixed, Stated)
                  .empty());
}

TEST(CallRegisterUnread, AStatedVectorParameterNobodyReadsIsNoReadOfTheCaller) {
  // As above, of a parameter in the second vector register.  A scalar takes
  // the first four or eight bytes of it, and an instruction may write or read
  // four of those alone.
  constexpr va_t Caller = 0x1000, Callee = 0x2000;
  constexpr unsigned First = kX64VectorFamilyBase, Second = First + 1;
  constexpr auto SecondBit = GPRFamilyMask{1} << Second;
  constexpr auto Arguments = (GPRFamilyMask{1} << First) | SecondBit;
  const auto Reads = [&](uint8_t Bytes) {
    RegisterStep Step;
    Step.Reads[Second] = Bytes;
    return Step;
  };
  const auto Writes = [&](uint8_t Bytes) {
    RegisterStep Step;
    Step.LowWrites[Second] = Bytes;
    return Step;
  };
  // `vaddsd xmm0, xmm1, xmm2` takes the bytes above its result from XMM1.
  const auto Lanes = [&](uint8_t Above) {
    RegisterStep Step;
    Step.VectorCopy = {First, Second, Above};
    Step.LowWrites[First] = Above;
    Step.Kills = GPRFamilyMask{1} << First;
    return Step;
  };
  RegisterStep Overwrites, Copies, Combines, Calls;
  Overwrites.Kills = SecondBit;
  Copies.VectorCopy = {First, Second};
  Combines.Bitwise = {First, First, Second};
  Calls.UnknownCall = true;
  struct Case {
    const char *What;
    std::vector<RegisterStep> Steps;
    bool FloatUnread, DoubleUnread;
  };
  const Case Cases[] = {
      {"no read", {RegisterStep{}}, true, true},
      {"a read of the float", {Reads(4)}, false, false},
      {"a read of the double", {Reads(8)}, false, false},
      {"a read of all", {Reads(16)}, false, false},
      {"overwritten", {Overwrites, Reads(16)}, true, true},
      {"overwritten too late", {Reads(4), Overwrites}, false, false},
      {"a float over it", {Writes(4), Reads(4)}, true, true},
      // The bytes above a float are none of its own.
      {"a float over a double", {Writes(4), Reads(8)}, true, false},
      {"a double over it", {Writes(8), Reads(8)}, true, true},
      {"a byte over it", {Writes(1), Reads(4)}, false, false},
      {"a copy", {Copies}, false, false},
      {"the bytes above a float", {Lanes(4)}, true, false},
      {"the bytes above a double", {Lanes(8)}, true, true},
      {"an operand", {Combines}, false, false},
      {"an undescribed call", {Calls}, false, false},
  };
  RegisterStep Call;
  Call.Callee = Callee;
  const auto Passes = body({Call});
  for (const Case &C : Cases) {
    SCOPED_TRACE(C.What);
    const auto Takes = body(C.Steps);
    const LocalRegisterEffectRefs Bodies{{Caller, &Passes}, {Callee, &Takes}};
    const auto Alone = solveCallRegisterEffects(Bodies, Arguments, Arguments);
    for (const uint8_t Bytes : {4, 8, 16}) {
      SCOPED_TRACE(static_cast<unsigned>(Bytes));
      StatedCallRegisters Stated;
      Stated.Parameters[Second] = Bytes;
      const auto Known = solveCallRegisterEffects(
          Bodies, Arguments, Arguments, {}, {}, {}, {}, {{Callee, Stated}});
      // Nothing proves a whole vector unread.
      const bool Unread = Bytes == 4   ? C.FloatUnread
                          : Bytes == 8 ? C.DoubleUnread
                                       : false;
      const auto Proof = Known.Unread.find(Callee);
      EXPECT_EQ(Proof != Known.Unread.end() &&
                    provesUnread(Proof->second, Second, Bytes),
                Unread);
      EXPECT_GE(Known.EntryReads.at(Callee)[Second], Bytes);
      // The caller reads what the callee's body does, statement or not.
      if (Unread)
        EXPECT_EQ(Known.EntryReads.at(Caller), Alone.EntryReads.at(Caller));
      else
        EXPECT_GE(Known.EntryReads.at(Caller)[Second], Bytes);
    }
  }
}

TEST(CallRegisterUnread, AStatedResultTellsWhichRegistersReturnsRead) {
  // A return hands back what is in the result's registers alone.  Without a
  // statement it may be in any of those a result takes.
  constexpr va_t Callee = 0x2000;
  constexpr unsigned Vector = kX64VectorFamilyBase;
  const auto Leaves = body({RegisterStep{}});
  const LocalRegisterEffectRefs Bodies{{Callee, &Leaves}};
  const auto Unread = [&](const std::map<va_t, StatedCallRegisters> &Stated,
                          unsigned Family) {
    const auto Proof = proveUnreadCallRegisters(Bodies, Stated);
    const auto At = Proof.find(Callee);
    return At != Proof.end() && provesUnread(At->second, Family, 4);
  };
  constexpr unsigned Word = x86reg::RAX / 8, Pair = x86reg::RDX / 8;
  for (const unsigned Family : {Word, Pair, Vector, Vector + 1, Vector + 3})
    EXPECT_FALSE(Unread({}, Family)) << Family;
  EXPECT_TRUE(Unread({}, Vector + 4));
  StatedCallRegisters Nothing, Integer, Float;
  Integer.Results[Word] = 8;
  Float.Results[Vector] = 4;
  for (const unsigned Family : {Word, Pair, Vector, Vector + 1}) {
    EXPECT_TRUE(Unread({{Callee, Nothing}}, Family)) << Family;
    EXPECT_EQ(Unread({{Callee, Integer}}, Family), Family != Word) << Family;
    EXPECT_EQ(Unread({{Callee, Float}}, Family), Family != Vector) << Family;
  }
  // The second half of the register the float is in is no part of it.
  const auto Proof = proveUnreadCallRegisters(Bodies, {{Callee, Float}});
  EXPECT_TRUE(Proof.at(Callee) &
              (GPRFamilyMask{1} << (Vector + kX64VectorArgumentFamilies)));
}

TEST(CallRegisterUnread, ASavedVectorArgumentIsRead) {
  // The prologue of a variadic function saves the vector registers where its
  // argument list reads them, which its steps do not show.
  constexpr va_t Callee = 0x2000;
  auto Saves = body({RegisterStep{}});
  Saves.SavesVectorArguments = true;
  StatedCallRegisters Stated;
  const auto Proof =
      proveUnreadCallRegisters({{Callee, &Saves}}, {{Callee, Stated}});
  const auto At = Proof.find(Callee);
  for (unsigned K = 0; K < kX64VectorArgumentFamilies; ++K)
    EXPECT_FALSE(At != Proof.end() &&
                 provesUnread(At->second, kX64VectorFamilyBase + K, 4))
        << K;
}

TEST(CallRegisterUnread, OnlyCoveredBytesStopAtAnOverwrittenFamily) {
  constexpr uint8_t Last =
      kX64VectorFamilyBase + kX64VectorArgumentFamilies - 1;
  constexpr uint8_t First = kX64VectorFamilyBase;
  constexpr auto LastBit = GPRFamilyMask{1} << Last;
  constexpr auto Arguments = vectorArgumentFamilies(kX64VectorArgumentFamilies);
  RegisterStep Call, Read, Write;
  Call.Callee = 2;
  Read.Reads[First] = sizeof(double);
  Read.Reads[Last] = sizeof(double);
  auto Caller = body({Call, Write, Read});
  Caller.Callees.insert(Call.Callee);
  auto Target = body({});
  Target.Writes = LastBit;
  const LocalRegisterEffectRefs Bodies{{1, &Caller}, {2, &Target}};
  for (uint8_t Bytes : {4, 8}) {
    SCOPED_TRACE(static_cast<int>(Bytes));
    Caller.Blocks[0].Steps[1].LowWrites[First] = Bytes;
    const auto Summary = solveCallRegisterEffects(Bodies, Arguments, Arguments);
    const auto &Reads = Summary.EntryReads.at(1);
    EXPECT_EQ(Reads[First], Bytes < sizeof(double) ? sizeof(double) : 0u);
    EXPECT_EQ(Reads[Last], 0);
  }
  // A bitwise operation can require both input registers in full.
  // The preceding scalar write settles only its own register.
  Write.LowWrites[First] = sizeof(float);
  RegisterStep Mix;
  Mix.Bitwise = {First, First, Last};
  Caller = body({Write, Mix});
  const auto Summary = solveCallRegisterEffects(Bodies, Arguments, Arguments);
  const auto &Reads = Summary.EntryReads.at(1);
  EXPECT_EQ(Reads[First], 0);
  EXPECT_EQ(Reads[Last], kX64VectorFamilyBytes);
}

TEST(CallRegisterUnread, ARecursiveScalarUsePrecedesTheReturnCopyDefault) {
  // The caller copies XMM2 to XMM0, then either returns it or passes it
  // through a pair of mutually recursive functions. A known scalar read of
  // XMM0 gives the width of the copy, just as a local read would.
  constexpr uint8_t Result = kX64VectorFamilyBase, Source = Result + 2;
  constexpr va_t Caller = 0x3000;
  constexpr auto Volatile = GPRFamilyMask{1} << Result;
  constexpr auto Arguments = GPRFamilyMask{1} << Source;
  for (bool Reverse : {false, true}) {
    const va_t User = Reverse ? 0x2000 : 0x1000;
    const va_t Relay = Reverse ? 0x1000 : 0x2000;
    RegisterStep Copy, CallRelay, CallUser;
    Copy.Kills = Volatile;
    Copy.VectorCopy = {Result, Source};
    CallRelay.Callee = Relay;
    CallUser.Callee = User;
    auto Branch = std::make_shared<LocalRegisterEffect>();
    Branch->Blocks = {{{Copy}, {1, 2}}, {{CallRelay}, {}}, {{}, {}}};
    Branch->Callees.insert(Relay);
    auto Pass = std::make_shared<LocalRegisterEffect>(body({CallUser}));
    Pass->Callees.insert(User);
    RetainedCallReads Previous;
    for (uint8_t Bytes : {8, 4, 0, 8}) {
      SCOPED_TRACE(Reverse);
      SCOPED_TRACE(static_cast<int>(Bytes));
      RegisterStep Read;
      Read.Reads[Result] = Bytes;
      auto Use = std::make_shared<LocalRegisterEffect>(body({Read, CallRelay}));
      Use->Callees.insert(Relay);
      const LocalRegisterEffectRefs Refs{
          {Caller, Branch.get()}, {User, Use.get()}, {Relay, Pass.get()}};
      auto Fresh = solveCallRegisterEffects(Refs, Volatile, Arguments);
      ASSERT_TRUE(Fresh.EntryReads.contains(Caller));
      EXPECT_EQ(Fresh.EntryReads.at(Caller)[Source],
                Bytes ? Bytes : kX64VectorFamilyBytes);
      RetainedCallReads Next;
      Next.Entries[Caller].Owner = Branch;
      Next.Entries[Relay].Owner = Pass;
      Next.Entries[User].Owner = Use;
      const auto Kept =
          solveRetainingCallReads(Refs, Volatile, Arguments, &Previous, Next);
      EXPECT_EQ(Kept.EntryReads, Fresh.EntryReads);
      Previous = std::move(Next);
    }
  }
}

TEST(CallRegisterUnread, AReturnedScalarCanSizeTheCopyOfItsCaller) {
  // The leaf returns XMM1 or a float it computes. The middle function
  // copies XMM0 to XMM1 for that call. In the outer function XMM2 goes
  // to XMM0, either as its result or as the middle function's argument.
  constexpr va_t Outer = 0x1000, Middle = 0x2000, Leaf = 0x3000;
  constexpr uint8_t Result = kX64VectorFamilyBase;
  constexpr auto Masks = vectorArgumentFamilies(3);
  const auto Copy = [](uint8_t Into, uint8_t From) {
    RegisterStep S;
    S.Kills = GPRFamilyMask{1} << Into;
    S.VectorCopy = {Into, From};
    return S;
  };
  RegisterStep Convert, CallLeaf, CallMiddle;
  CallMiddle.Callee = Middle;
  CallLeaf.Callee = Leaf;
  LocalRegisterEffect A, B, C;
  A.Callees.insert(Middle);
  B.Callees.insert(Leaf);
  A.Blocks = {
      {{Copy(Result, Result + 2)}, {1, 2}}, {{CallMiddle}, {}}, {{}, {}}};
  B.Blocks = {{{Copy(Result + 1, Result), CallLeaf}, {}}};
  for (uint8_t Width : {4, 8, 16}) {
    SCOPED_TRACE(static_cast<int>(Width));
    Convert.LowWrites[Result] = Width;
    C.Blocks = {
        {{Copy(Result, Result + 1)}, {1, 2}}, {{Convert}, {}}, {{}, {}}};
    const LocalRegisterEffectRefs Bodies{{Outer, &A}, {Middle, &B}, {Leaf, &C}};
    const auto Output = solveCallRegisterEffects(Bodies, Masks, Masks);
    ASSERT_EQ(Output.EntryReads.size(), 3u);
    EXPECT_EQ(Output.EntryReads.at(Leaf)[Result + 1], Width);
    EXPECT_EQ(Output.EntryReads.at(Middle)[Result], Width);
    EXPECT_EQ(Output.EntryReads.at(Outer)[Result + 2], Width);
  }
}

TEST(CallRegisterUnread, AResultCopiedBeforeABranchIsReadFromItsRegister) {
  // `movaps xmm0, xmm1; cmp ecx, 4; jge done; cvtsd2ss xmm0, xmm2; done: ret`
  // returns its second argument on one way: nothing but the return reads the
  // copy, and callers passed zero for the argument.  The float beside it says
  // how much of the argument the result is.  A copy that every way overwrites
  // or that only calls follow is no result, and neither is one in XMM1.
  constexpr va_t Function = 0x1000, Callee = 0x2000;
  constexpr unsigned Result = kX64VectorFamilyBase, Argument = Result + 2;
  constexpr uint8_t All = kX64VectorFamilyBytes;
  const auto Bit = [](unsigned Family) { return GPRFamilyMask{1} << Family; };
  const auto Copies = [&](unsigned Into) {
    RegisterStep Step;
    Step.VectorCopy = {static_cast<uint8_t>(Into),
                       static_cast<uint8_t>(Argument)};
    Step.Kills = Bit(Into);
    return Step;
  };
  const auto Converts = [&](uint8_t Bytes) {
    RegisterStep Step;
    Step.LowWrites[Result] = Bytes;
    return Step;
  };
  // `vcvtsd2ss xmm0, xmm3, xmm3`: a scalar beside another register's lanes.
  const auto Computes = [&](unsigned Lanes, uint8_t Bytes) {
    RegisterStep Step = Converts(Bytes);
    Step.VectorCopy = {static_cast<uint8_t>(Result),
                       static_cast<uint8_t>(Lanes), Bytes};
    Step.Kills = Bit(Result);
    return Step;
  };
  RegisterStep Overwrites, ReadsFloat, Calls, Imports, Leaves;
  Overwrites.Kills = Bit(Result);
  ReadsFloat.Reads[Result] = 4;
  Calls.Callee = Callee;
  Imports.UnknownCall = true;
  Leaves.Callee = Callee;
  Leaves.TailCallee = true;
  // The ways from the entry block join in the last one, or each returns.
  using Steps = std::vector<RegisterStep>;
  struct Case {
    const char *What;
    Steps Entry, OneWay, OtherWay;
    bool Joins;
    uint8_t Read;
  };
  const Steps Copy = {Copies(Result)};
  const Case Cases[] = {
      {"returned both ways", Copy, {}, {}, true, All},
      {"beside a float", Copy, {Converts(4)}, {}, true, 4},
      {"beside a double", Copy, {Converts(8)}, {}, true, 8},
      {"beside a float over another register's lanes",
       Copy,
       {Computes(Argument + 1, 4)},
       {},
       true,
       4},
      {"only lanes above a result", {Computes(Argument, 8)}, {}, {}, true, 0},
      {"beside a float over another value",
       Copy,
       {Overwrites, Converts(4)},
       {},
       true,
       4},
      {"beside a value", Copy, {Overwrites}, {}, true, All},
      {"beside a float a call follows",
       Copy,
       {Converts(4), Calls},
       {},
       true,
       All},
      {"beside a float another value follows",
       Copy,
       {Converts(4), Overwrites},
       {},
       true,
       All},
      {"returned at once beside a float", {}, {Converts(4)}, Copy, false, 4},
      {"returned at once beside a value", {}, {Overwrites}, Copy, false, All},
      {"half of a pair beside a float",
       {},
       {Converts(4)},
       {Copies(Result), Copies(Result + 1)},
       false,
       All},
      {"read as a float", Copy, {ReadsFloat}, {}, true, 4},
      {"overwritten both ways", Copy, {Converts(4)}, {Overwrites}, true, 0},
      {"called both ways", Copy, {Calls}, {Imports}, true, 0},
      {"left for another function", Copy, {Leaves}, {Leaves}, false, 0},
      {"a copy for no result", {Copies(Result + 1)}, {}, {}, true, 0},
  };
  const auto Nothing = body({RegisterStep{}});
  for (const Case &C : Cases) {
    SCOPED_TRACE(C.What);
    LocalRegisterEffect Effect;
    const std::vector<size_t> Then =
        C.Joins ? std::vector<size_t>{3} : std::vector<size_t>{};
    Effect.Blocks = {
        {C.Entry, {1, 2}}, {C.OneWay, Then}, {C.OtherWay, Then}, {{}, {}}};
    const auto Summaries = solveCallRegisterEffects(
        LocalRegisterEffectRefs{{Function, &Effect}, {Callee, &Nothing}},
        Bit(Result) | Bit(Result + 1), Bit(Argument));
    EXPECT_EQ(Summaries.EntryReads.at(Function)[Argument], C.Read);
  }
}

} // namespace
