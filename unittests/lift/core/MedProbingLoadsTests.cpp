//===- MedProbingLoadsTests.cpp - Loads that matter for their fault ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "MedBodyBuilder.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedProbingLoads.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionWindowsEH.h"
#include "neverd/loader/LanguageEHGo.h"

#include "llvm/ADT/STLExtras.h"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace neverd;
using namespace med_body;
using med_body::reg;

/// The accesses of \p Funcs' first function that C keeps for their own sake,
/// as offsets from its entry.
std::vector<uint64_t> kept(std::vector<MedFunc> Funcs,
                           const BinaryImage &Image) {
  markProbingLoads(Funcs, Image);
  std::vector<uint64_t> Result;
  for (const MedBlock &Block : Funcs.front().Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.SourceObserved)
        Result.push_back(Op.Addr - Entry);
  return Result;
}

std::vector<uint64_t> kept(Body &B, const BinaryImage &Image = image()) {
  B.add(NdOp::RETURN, none(), {});
  return kept(std::vector<MedFunc>{B.Func}, Image);
}

using Places = std::vector<uint64_t>;

TEST(MedProbingLoads, AnUnreadLoadStaysWhereItsFaultIsAnException) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    Body B;
    B.load(First);
    EXPECT_EQ(kept(B, image(Format)),
              Format == BinaryFormat::COFF ? Places{0} : Places{});
    // Dead code elimination asks before all functions are known.
    EXPECT_EQ(ProbingLoads(B.Func, nullptr, Arch::X64, Format).possible(),
              Format == BinaryFormat::COFF);
  }
}

TEST(MedProbingLoads, GosOwnNilChecksStayOut) {
  BinaryImage Go = image();
  Go.ExceptionMetadata.GoModule.emplace();
  Body B;
  B.load(First);
  EXPECT_EQ(kept(B, Go), Places{});
  EXPECT_FALSE(ProbingLoads(B.Func, &Go, Go.Arch, Go.Format).possible());
}

TEST(MedProbingLoads, AReadValueNeedsNoMark) {
  Body B;
  B.store(number(Variables), B.load(First));
  // The operation of a call does not name its arguments.
  const MedVar Argument = B.load(Second);
  B.call("sub_140009000");
  B.Func.CallInfos.back().Args = {Argument};
  EXPECT_EQ(kept(B), Places{});
}

TEST(MedProbingLoads, AnEarlierMarkIsDecidedAnew) {
  // Dead code elimination marks what no register carries before it knows the
  // calls and what calls the function.
  Body B;
  B.load(number(Constants));
  B.store(number(Variables), B.load(First));
  for (MedOp &Op : B.Func.Blocks[0].Ops)
    if (Op.Opcode == NdOp::LOAD)
      Op.SourceObserved = true;
  EXPECT_EQ(kept(B), Places{});
}

TEST(MedProbingLoads, TheResultOfAVoidFunctionIsUnread) {
  for (bool ReturnsNoValue : {false, true}) {
    Body B;
    B.Func.ReturnsNoValue = ReturnsNoValue;
    const MedVar Result =
        B.add(NdOp::LOAD, reg(kResult, x86reg::RAX, 1), {First});
    B.add(NdOp::RETURN, none(), {Result});
    EXPECT_EQ(kept({B.Func}, image()), ReturnsNoValue ? Places{0} : Places{});
  }
}

TEST(MedProbingLoads, WhatAReturnLeavesInTheResultRegisterIsRead) {
  // An ARM64 return names the address it returns to, not the result.
  BinaryImage Image = image();
  Image.Arch = Arch::AArch64;
  const uint64_t Register = getTargetRegInfo(Arch::AArch64).IntReturnReg;
  const auto Result = [&](int Version, uint16_t Size) {
    MedVar V = reg(kResult + Size, Register, Version);
    V.TheArch = Arch::AArch64;
    V.Size = Size;
    return V;
  };
  enum class Way { Left, Replaced, OfAVoidFunction };
  for (bool OtherBlock : {false, true})
    for (Way W : {Way::Left, Way::Replaced, Way::OfAVoidFunction}) {
      Body B;
      B.Func.ReturnsNoValue = W == Way::OfAVoidFunction;
      // `ldr w0, [x8]` also clears the upper half.
      const MedVar Word = B.add(NdOp::LOAD, Result(1, 4), {First});
      B.add(NdOp::INT_ZEXT, Result(1, 8), {Word});
      if (W == Way::Replaced)
        B.add(NdOp::COPY, Result(2, 8), {number(1)});
      if (OtherBlock) {
        B.block({0});
        B.block({1});
      }
      EXPECT_EQ(kept(B, Image), W == Way::Left ? Places{} : Places{0});
    }
  // The address it returns to is no value of the program.
  Body Leaves;
  Leaves.Func.ReturnsNoValue = false;
  MedVar Target = Leaves.value();
  Target.TheArch = Arch::AArch64;
  Leaves.add(NdOp::LOAD, Target, {First});
  Leaves.add(NdOp::RETURN, none(), {Target});
  EXPECT_EQ(kept({Leaves.Func}, Image), Places{0});
  // One way to the return leaves something else there.
  Body B;
  B.Func.ReturnsNoValue = false;
  const int Then = B.block({0});
  const uint64_t Lost = B.Address - Entry;
  B.add(NdOp::LOAD, Result(1, 8), {First});
  B.add(NdOp::COPY, Result(2, 8), {number(1)});
  const int Else = B.block({0});
  B.add(NdOp::LOAD, Result(3, 8), {Second});
  B.block({Then, Else});
  EXPECT_EQ(kept(B, Image), Places{Lost});
}

TEST(MedProbingLoads, TheSecondWordOfAResultIsRead) {
  // `mov edx, [ecx]; ret` ends a function of a 64-bit result.
  BinaryImage Image = image();
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  MedVar High = reg(kResult, getTargetRegInfo(Arch::X86).IntReturnReg2, 1);
  High.TheArch = Arch::X86;
  High.Size = 4;
  for (uint16_t Size : {4, 8}) {
    Body B;
    B.Func.CC = CallingConv::CDECL;
    B.Func.ReturnsNoValue = false;
    B.Func.ReturnType = NdType::makeInt(Size, false);
    B.add(NdOp::LOAD, High, {First});
    EXPECT_EQ(kept(B, Image), Size == 4 ? Places{0} : Places{});
  }
}

TEST(MedProbingLoads, AnIntegerResultStandsInNoFloatingRegister) {
  // `movups xmm0, [rcx]` in a function that returns a number: XMM0 would
  // hold the result of a function of a floating type.
  MedVar Wide =
      reg(kResult, getTargetRegInfo(Arch::X64).FPReturnReg, /*Version=*/1);
  Wide.Size = 16;
  const std::pair<TypeRef, bool> Results[] = {{nullptr, true},
                                              {NdType::makeFloat(8), true},
                                              {NdType::makeInt(4), false},
                                              {NdType::makeVoid(), false}};
  for (const auto &[Type, MayHoldIt] : Results) {
    Body B;
    B.Func.ReturnsNoValue = false;
    B.Func.ReturnType = Type;
    B.add(NdOp::LOAD, Wide, {First});
    EXPECT_EQ(kept(B), MayHoldIt ? Places{} : Places{0});
  }
}

TEST(MedProbingLoads, TheOwnFrameIsAlwaysThere) {
  Body B;
  B.load(B.plus(StackPointer, number(0x20)));
  B.load(B.plus(FramePointer, number(uint64_t(-8))));
  // An index stays in the array it starts from, whichever comes first.
  const MedVar Array = B.plus(StackPointer, number(0x40));
  B.load(B.plus(Array, First));
  B.load(B.plus(First, Array));
  EXPECT_EQ(kept(B), Places{});
}

TEST(MedProbingLoads, AnEntryValuesOwnCopyDefinesNothing) {
  Body B;
  B.add(NdOp::COPY, First, {First});
  B.load(First);
  EXPECT_EQ(kept(B), Places{4});
}

TEST(MedProbingLoads, OnlyWhatTheImageMapsIsAlwaysThere) {
  Body B;
  B.load(number(Constants + 8));
  B.load(number(Variables + 8));
  B.load(number(0x10));
  EXPECT_EQ(kept(B), (Places{8}));

  BinaryImage Hidden = image();
  Hidden.Segments[1].Flags = SegmentFlags::None;
  EXPECT_EQ(kept(B, Hidden), (Places{0, 8}));
}

TEST(MedProbingLoads, AnUnspecifiedStackPointerNamesNoPlace) {
  // An ARM64 handler's epilogue restores registers nobody reads through the
  // stack pointer it was entered with, which nothing describes.
  Body B;
  MedVar Unknown;
  Unknown.Kind = MedVar::Unspecified;
  Unknown.TheArch = Arch::X64;
  Unknown.Id = MedVar::UnspecifiedId;
  Unknown.Size = 8;
  B.load(Unknown);
  B.load(B.plus(Unknown, number(8)));
  EXPECT_EQ(kept(B), Places{});
}

TEST(MedProbingLoads, AJoinPointsWhereAllItsWaysDo) {
  for (bool Program : {false, true}) {
    Body B;
    const MedVar Near = B.plus(StackPointer, number(0x20));
    const MedVar Far = Program ? First : B.plus(StackPointer, number(0x40));
    const int Then = B.block({0}), Else = B.block({0});
    B.block({Then, Else});
    const MedVar Joined = B.join({{Then, Near}, {Else, Far}});
    const uint64_t Load = B.Address - Entry;
    B.load(Joined);
    EXPECT_EQ(kept(B), Program ? Places{Load} : Places{});
  }
}

TEST(MedProbingLoads, APointerALoopStepsOnStaysWhereItStarted) {
  for (bool Program : {false, true}) {
    Body B;
    const MedVar Start = Program ? First : B.plus(StackPointer, number(0x20));
    const int Loop = B.block({0});
    B.Func.Blocks[Loop].Preds.push_back(Loop);
    B.Func.Blocks[Loop].Succs.push_back(Loop);
    const MedVar Next = B.value();
    const MedVar Cursor = B.join({{0, Start}, {Loop, Next}});
    B.add(NdOp::INT_ADD, Next, {Cursor, number(8)});
    const uint64_t Ahead = B.Address - Entry;
    B.load(Next);
    const uint64_t Here = B.Address - Entry;
    B.load(Cursor);
    B.block({Loop});
    EXPECT_EQ(kept(B), Program ? (Places{Ahead, Here}) : Places{});
  }
}

TEST(MedProbingLoads, ALongChainOfJoinsIsFollowedToItsEnd) {
  // A test program's `if (x) count = 0;` hundreds of times over leaves the
  // frame address in one register, joined after each of them.
  Body B;
  MedVar Frame = B.plus(StackPointer, number(0x20));
  int Before = 0;
  for (int I = 0; I < 400; ++I) {
    const int Then = B.block({Before});
    const MedVar Copy = B.add(NdOp::COPY, B.value(), {Frame});
    const int After = B.block({Before, Then});
    Frame = B.join({{Before, Frame}, {Then, Copy}});
    Before = After;
  }
  B.load(B.plus(Frame, number(8)));
  EXPECT_EQ(kept(B), Places{});
}

TEST(MedProbingLoads, ASecondLookAsksNothingNew) {
  // Each access forms its address on its own.
  const auto Field = [](Body &B) { return B.plus(First, number(0x20)); };
  for (bool Stored : {false, true}) {
    Body B;
    if (Stored)
      B.store(Field(B), Second);
    else
      B.store(number(Variables), B.load(Field(B)));
    B.load(Field(B));
    EXPECT_EQ(kept(B), Places{});
  }
  for (bool Stored : {false, true}) {
    // Less was looked at before.
    Body B;
    if (Stored)
      B.store(Field(B), MedVar::makeConst(0, 4));
    else
      B.store(number(Variables), B.load(Field(B), 4));
    const MedVar Address = Field(B);
    const uint64_t Load = B.Address - Entry;
    B.load(Address);
    EXPECT_EQ(kept(B), Places{Load});
  }
  {
    // Another part of the same value names another place.
    Body B;
    const auto Part = [&](uint16_t Size) {
      return B.add(NdOp::INT_ZEXT, B.value(),
                   {B.add(NdOp::SUBBYTES, B.value(Size), {First, number(0)})});
    };
    B.store(number(Variables), B.load(Part(4)));
    const MedVar Address = Part(2);
    const uint64_t Load = B.Address - Entry;
    B.load(Address);
    EXPECT_EQ(kept(B), Places{Load});
  }
  {
    // The routine called in between may have unmapped the place.
    Body B;
    B.store(Field(B), Second);
    B.call("sub_140009000");
    const MedVar Address = Field(B);
    const uint64_t Load = B.Address - Entry;
    B.load(Address);
    EXPECT_EQ(kept(B), Places{Load});
  }
  for (bool Checks : {false, true}) {
    // So may an instruction with effects of its own, but no mere check.
    Body B;
    B.store(Field(B), Second);
    if (Checks)
      B.add(NdOp::INTRINSIC, none(),
            {MedVar::makeConst(uint64_t(Intrinsic::RequireAligned), 2), First,
             number(16)});
    else
      B.add(NdOp::INTRINSIC, none(),
            {MedVar::makeConst(uint64_t(Intrinsic::Syscall), 2)});
    const MedVar Address = Field(B);
    const uint64_t Load = B.Address - Entry;
    B.load(Address);
    EXPECT_EQ(kept(B), Checks ? Places{} : Places{Load});
  }
}

TEST(MedProbingLoads, APriorWiderAccessCoversABoundedIndex) {
  for (uint64_t Bound : {3, 15}) {
    Body B;
    B.store(First, number(0));
    const MedVar Index =
        B.add(NdOp::INT_AND, B.value(), {Second, number(Bound)});
    const MedVar Address = B.plus(First, Index);
    const uint64_t Load = B.Address - Entry;
    B.load(Address, 1);
    EXPECT_EQ(kept(B), Bound == 3 ? Places{} : Places{Load});
  }
}

TEST(MedProbingLoads, ATruncatedIndexBaseDoesNotProveCoverage) {
  Body B;
  B.store(First, number(0));
  const MedVar Low = B.add(NdOp::SUBBYTES, B.value(4), {First, number(0)});
  const MedVar Index =
      B.add(NdOp::INT_ADD, B.value(4), {Low, MedVar::makeConst(4, 4)});
  const MedVar Wide = B.add(NdOp::INT_ZEXT, B.value(), {Index});
  const uint64_t Load = B.Address - Entry;
  B.load(Wide, 1);
  EXPECT_EQ(kept(B), Places{Load});
}

TEST(MedProbingLoads, TheFirstLookCountsOnTheOneWayThere) {
  enum class Way { One, Another, AnException };
  for (Way Other : {Way::One, Way::Another, Way::AnException}) {
    Body B;
    const int Look = B.block({0});
    B.store(First, Second);
    const int After =
        Other == Way::Another ? B.block({Look, 0}) : B.block({Look});
    if (Other == Way::AnException)
      B.Func.Blocks[After].ExceptionalPreds.emplace_back(
          0, B.Address, ExceptionalEdgeKind::SEHHandler);
    const uint64_t Load = B.Address - Entry;
    B.load(First);
    EXPECT_EQ(kept(B), Other == Way::One ? Places{} : Places{Load});
  }
}

TEST(MedProbingLoads, TheWriteOfOneInstructionFaultsForItsRead) {
  // `and qword ptr [rcx], 0` reads what it does not use.
  for (bool SameInstruction : {false, true}) {
    Body B;
    B.load(First);
    B.SameInstruction = SameInstruction;
    B.store(First, number(0));
    EXPECT_EQ(kept(B), SameInstruction ? Places{} : Places{0});
  }
}

TEST(MedProbingLoads, ARuntimeVariableIsAlwaysThere) {
  for (const char *Name : {"__p___argc", "_errno", "malloc"}) {
    Body B;
    const MedVar Address = B.call(Name);
    B.load(Address, 4);
    EXPECT_EQ(kept(B), Name == std::string("malloc") ? Places{4} : Places{})
        << Name;
  }
}

/// \p Image's function at another address with a scope whose callback the
/// function at Entry is.
void nameCallback(BinaryImage &Image, SEHScopeKind Kind) {
  ExceptionFunction Parent;
  Parent.CodeRange = {Entry + 0x800, Entry + 0x900};
  SEHScopeRecord Scope;
  Scope.GuardedRange = Parent.CodeRange;
  Scope.Kind = Kind;
  Scope.FilterOrFinallyVA = Entry;
  Parent.SEH.emplace().Scopes = {Scope};
  Image.ExceptionMetadata.Functions.push_back(std::move(Parent));
}

TEST(MedProbingLoads, ACallbackReadsTheFrameItIsGiven) {
  for (SEHScopeKind Kind : {SEHScopeKind::Filter, SEHScopeKind::Finally}) {
    BinaryImage Image = image();
    nameCallback(Image, Kind);
    Body B;
    const MedVar Slot = B.plus(Second, number(0x38));
    const uint64_t Local = B.Address - Entry;
    // A pointer of the parent's may be bad all the same.
    const uint64_t Pointed = Local + 4;
    B.load(B.load(Slot));
    EXPECT_EQ(kept(B, Image), Places{Pointed});
    // To anyone else it is a pointer like any other.
    EXPECT_EQ(kept(B), (Places{Pointed}));
    Body Alone;
    Alone.load(Alone.plus(Second, number(0x38)));
    EXPECT_EQ(kept(Alone, Image), Places{});
    EXPECT_EQ(kept(Alone), Places{4});
  }
}

TEST(MedProbingLoads, AFilterReadsTheExceptionItIsGiven) {
  // GetExceptionCode() is `(*Pointers->ExceptionRecord).ExceptionCode`.
  const auto Code = [](Body &B) { B.load(B.load(First), 4); };
  const auto NestedCode = [](Body &B) {
    const MedVar Record = B.load(First);
    B.load(B.load(B.plus(Record, number(8))), 4);
  };
  BinaryImage Filtered = image(), Ended = image();
  nameCallback(Filtered, SEHScopeKind::Filter);
  nameCallback(Ended, SEHScopeKind::Finally);
  {
    Body B;
    Code(B);
    EXPECT_EQ(kept(B, Filtered), Places{});
    // A termination handler's first argument is a flag.
    EXPECT_EQ(kept(B, Ended), Places{4});
  }
  {
    // There need not be a nested record.
    Body B;
    NestedCode(B);
    EXPECT_EQ(kept(B, Filtered), Places{12});
  }
  {
    // The context comes second.
    Body B;
    B.load(B.load(B.plus(First, number(8))), 4);
    EXPECT_EQ(kept(B, Filtered), Places{});
    EXPECT_EQ(kept(B, Ended), Places{8});
  }
  {
    // The register need not hold the argument any more.
    Body B;
    const int Then = B.block({0});
    B.block({0, Then});
    PhiNode Joined;
    Joined.Output = reg(kFirst, First.RegOff, 1);
    Joined.Args = {{0, First}, {Then, reg(kOther, x86reg::R8, 0)}};
    B.Func.Blocks[B.At].Phis.push_back(Joined);
    const uint64_t Record = B.Address - Entry;
    B.load(B.load(Joined.Output), 4);
    EXPECT_EQ(kept(B, Filtered), Places{Record + 4});
  }
}

TEST(MedProbingLoads, ACallbackReadsTheFrameItsParentsRegisterHolds) {
  // An ARM64 callback inherits the callee-saved registers. The parent knows
  // which of them holds its frame.
  BinaryImage Image = image();
  Image.Arch = Arch::AArch64;
  nameCallback(Image, SEHScopeKind::Finally);
  MedVar Saved = reg(kOther, a64reg::X19, 0);
  Saved.TheArch = Arch::AArch64;
  for (bool Frame : {false, true}) {
    Body B;
    B.load(Saved);
    B.add(NdOp::RETURN, none(), {});
    MedFunc Parent;
    Parent.Entry = Entry + 0x800;
    SEHFuncletRegisterValue &Value =
        Parent.SEHFuncletRegisters[Entry][Saved.RegOff];
    Value.ValueKind = Frame ? SEHFuncletRegisterValue::Kind::EntryStackOffset
                            : SEHFuncletRegisterValue::Kind::EntryArgument;
    EXPECT_EQ(kept({B.Func, Parent}, Image), Frame ? Places{} : Places{0});
  }
}

TEST(MedProbingLoads, WhatRestsInTheOwnFrameIsUnread) {
  // MSVC without optimization keeps `*p` of `(void)*p` in a local.
  for (bool ReadBack : {false, true}) {
    Body B;
    B.Func.FrameSize = 0x40;
    const MedVar Slot = B.plus(StackPointer, number(uint64_t(-0x10)));
    const uint64_t Load = B.Address - Entry;
    B.store(Slot, B.load(First));
    if (ReadBack)
      B.store(number(Variables), B.load(Slot));
    EXPECT_EQ(kept(B), ReadBack ? Places{} : Places{Load});
  }
}

/// Ends the block with a branch that the word at \p Address decides.
void branchOn(Body &B, const MedVar &Address) {
  const MedVar Zero =
      B.add(NdOp::INT_EQUAL, B.value(1), {B.load(Address), number(0)});
  B.add(NdOp::COND_BR, none(), {number(0), Zero});
}

/// One way of a choice.
using Way = std::function<void(Body &)>;

/// Whether anything depends on `*p` in `if (*p) One else Other`.
bool decides(const Way &One, const Way &Other) {
  Body B;
  branchOn(B, First);
  const int Then = B.block({0});
  One(B);
  const int Else = B.block({0});
  Other(B);
  B.block({Then, Else});
  return !llvm::is_contained(kept(B), 0);
}

TEST(MedProbingLoads, AChoiceOfEqualWaysReadsNothing) {
  const auto Nothing = [](Body &) {};
  const auto Stores = [](MedVar Value, va_t To = Variables) -> Way {
    return [=](Body &B) { B.store(number(To), Value); };
  };
  EXPECT_FALSE(decides(Nothing, Nothing));
  EXPECT_TRUE(decides(Stores(number(1)), Nothing));
  EXPECT_FALSE(decides(Stores(number(1)), Stores(number(1))));
  EXPECT_TRUE(decides(Stores(number(1)), Stores(number(2))));
  EXPECT_TRUE(decides(Stores(number(1)), Stores(MedVar::makeConst(1, 4))));
  EXPECT_TRUE(decides(Stores(number(1)), Stores(number(1), Variables + 8)));
  EXPECT_TRUE(decides(Stores(First), Stores(Second)));

  // The same is what comes of the same operations.
  const auto Computes = [](NdOp Op, MedVar V, MedVar W) -> Way {
    return [=](Body &B) {
      B.store(number(Variables), B.add(Op, B.value(), {V, W}));
    };
  };
  const Way Sum = Computes(NdOp::INT_ADD, Second, number(1));
  EXPECT_FALSE(decides(Sum, Sum));
  EXPECT_TRUE(decides(Sum, Computes(NdOp::INT_ADD, Second, number(2))));
  EXPECT_TRUE(decides(Sum, Computes(NdOp::INT_SUB, Second, number(1))));
  EXPECT_TRUE(decides(Computes(NdOp::INT_SUB, First, Second),
                      Computes(NdOp::INT_SUB, Second, First)));

  // Without optimization one of the ways may keep a value nobody reads, and
  // jumps where the other goes on.
  const auto Copies = [&](Body &B) {
    B.add(NdOp::COPY, B.value(), {Second});
    Sum(B);
    B.add(NdOp::BRANCH, none(), {number(0)});
  };
  EXPECT_FALSE(decides(Copies, Sum));
  const auto Jumps = [](Body &B) { B.add(NdOp::BRANCH, none(), {number(0)}); };
  EXPECT_FALSE(decides(Jumps, [](Body &) {}));

  // Two accesses in another segment or order are others.
  const auto Marked = [](auto Mark) -> Way {
    return [=](Body &B) {
      B.store(number(Variables), number(1));
      Mark(B.Func.Blocks[B.At].Ops.back());
    };
  };
  const Way Segment = Marked(
      [](MedOp &Op) { Op.MemoryAddressSpace = NdMemoryAddressSpace::X86GS; });
  const Way Ordered =
      Marked([](MedOp &Op) { Op.MemoryOrdering = NdMemoryOrdering::Release; });
  EXPECT_FALSE(decides(Segment, Segment));
  EXPECT_TRUE(decides(Segment, Stores(number(1))));
  EXPECT_FALSE(decides(Ordered, Ordered));
  EXPECT_TRUE(decides(Ordered, Stores(number(1))));

  // What a store between them leaves is not what was there before.
  const auto Moves = [](bool After) -> Way {
    return [=](Body &B) {
      MedVar V;
      if (!After)
        V = B.load(Second);
      B.store(Second, number(5));
      if (After)
        V = B.load(Second);
      B.store(number(Variables), V);
    };
  };
  EXPECT_FALSE(decides(Moves(true), Moves(true)));
  EXPECT_FALSE(decides(Moves(false), Moves(false)));
  EXPECT_TRUE(decides(Moves(true), Moves(false)));

  // What a call passes stands beside it.
  const auto Calls = [](const char *Name, MedVar Argument,
                        bool Result = false) -> Way {
    return [=](Body &B) {
      const MedVar Value = B.call(Name);
      B.Func.CallInfos.back().Args = {Argument};
      if (Result)
        B.store(number(Variables), Value);
    };
  };
  EXPECT_FALSE(decides(Calls("work", Second), Calls("work", Second)));
  EXPECT_TRUE(decides(Calls("work", Second), Calls("rest", Second)));
  EXPECT_TRUE(decides(Calls("work", number(1)), Calls("work", number(2))));
  EXPECT_FALSE(
      decides(Calls("work", Second, true), Calls("work", Second, true)));
  EXPECT_TRUE(decides(Calls("work", Second, true), Calls("work", Second)));

  // The second call may give another result than the first.
  const auto Keeps = [](bool Again) -> Way {
    return [=](Body &B) {
      const MedVar One = B.call("next"), Two = B.call("next");
      B.store(number(Variables), Again ? Two : One);
    };
  };
  EXPECT_FALSE(decides(Keeps(true), Keeps(true)));
  EXPECT_TRUE(decides(Keeps(true), Keeps(false)));
}

TEST(MedProbingLoads, WaysThatRaiseToDifferentPlacesDiffer) {
  for (const bool Raises : {false, true}) {
    Body B;
    branchOn(B, First);
    const int Then = B.block({0});
    B.call("work");
    const int Else = B.block({0});
    B.call("work");
    B.block({Then, Else});
    B.add(NdOp::RETURN, none(), {});
    for (const int From : {Then, Else}) {
      const int Pad = B.block({});
      B.store(number(Variables + From), number(1));
      B.add(NdOp::RETURN, none(), {});
      if (Raises)
        B.Func.Blocks[From].ExceptionalSuccs.emplace_back().BlockId = Pad;
    }
    EXPECT_EQ(kept({B.Func}, image()), Raises ? Places{} : Places{0});
  }
}

TEST(MedProbingLoads, WhatAReturnLeavesTellsTwoOfThemApart) {
  // `return *p ? One : Other;` with a return for each. An x64 return names its
  // result, an ARM64 return and a floating one do not.
  enum class Result { None, Named, Floating, InRegister };
  for (Result R :
       {Result::None, Result::Named, Result::Floating, Result::InRegister})
    for (const bool Ahead : {false, true})
      for (const uint64_t Last : {1, 2}) {
        BinaryImage Image = image();
        if (R == Result::InRegister)
          Image.Arch = Arch::AArch64;
        const TargetRegInfo &TRI = getTargetRegInfo(Image.Arch);
        Body B;
        B.Func.ReturnsNoValue = R == Result::None;
        branchOn(B, First);
        const auto Returns = [&](uint64_t Value, int Version) {
          B.block({0});
          MedVar V =
              reg(kResult,
                  R == Result::Floating ? TRI.FPReturnReg : TRI.IntReturnReg,
                  Version);
          V.TheArch = Image.Arch;
          B.add(NdOp::COPY, V, {number(Value)});
          // The result may be there before the block that returns begins.
          if (Ahead)
            B.block({static_cast<int>(B.At)});
          if (R == Result::Named || R == Result::None)
            B.add(NdOp::RETURN, none(), {V});
          else
            B.add(NdOp::RETURN, none(), {Second});
        };
        Returns(1, 1);
        Returns(Last, 2);
        // Where another block sets it, nothing compares what it sets.
        const bool Told =
            R != Result::None && (Last == 2 || (Ahead && R != Result::Named));
        EXPECT_EQ(kept({B.Func}, Image), Told ? Places{} : Places{0})
            << static_cast<int>(R) << Ahead << Last;
      }
}

TEST(MedProbingLoads, WhatStandsInTheRegisterBeforeIsTheSame) {
  // `x = 5; if (*p) return x; return x;`
  BinaryImage Image = image();
  Image.Arch = Arch::AArch64;
  Body B;
  B.Func.ReturnsNoValue = false;
  MedVar V = reg(kResult, getTargetRegInfo(Arch::AArch64).IntReturnReg, 1);
  V.TheArch = Arch::AArch64;
  B.add(NdOp::COPY, V, {number(5)});
  const uint64_t Look = B.Address - Entry;
  branchOn(B, First);
  for (int I = 0; I < 2; ++I) {
    B.block({0});
    B.add(NdOp::RETURN, none(), {Second});
  }
  EXPECT_EQ(kept({B.Func}, Image), Places{Look});
}

TEST(MedProbingLoads, WhatChoosesAValueIsRead) {
  // `x = *p ? One : Other;`
  using Value = std::function<MedVar(Body &)>;
  const auto Chooses = [](const Value &One, const Value &Other,
                          bool Stored = true) {
    Body B;
    branchOn(B, First);
    const int Then = B.block({0});
    const MedVar V = One(B);
    const int Else = B.block({0});
    const MedVar W = Other(B);
    B.block({Then, Else});
    const MedVar Joined = B.join({{Then, V}, {Else, W}});
    if (Stored)
      B.store(number(Variables), Joined);
    return !llvm::is_contained(kept(B), 0);
  };
  const auto Is = [](MedVar V) -> Value { return [=](Body &) { return V; }; };
  const auto Plus = [](uint64_t Offset) -> Value {
    return [=](Body &B) { return B.plus(Second, number(Offset)); };
  };
  const Value Copy = [](Body &B) {
    return B.add(NdOp::COPY, B.value(), {Second});
  };
  EXPECT_TRUE(Chooses(Is(First), Is(Second)));
  EXPECT_FALSE(Chooses(Is(First), Is(Second), /*Stored=*/false));
  EXPECT_FALSE(Chooses(Is(Second), Is(Second)));
  EXPECT_FALSE(Chooses(Is(Second), Copy));
  EXPECT_TRUE(Chooses(Is(number(1)), Is(number(2))));
  EXPECT_FALSE(Chooses(Is(number(1)), Is(number(1))));
  EXPECT_FALSE(Chooses(Plus(8), Plus(8)));
  EXPECT_TRUE(Chooses(Plus(8), Plus(16)));
  EXPECT_TRUE(Chooses(Plus(8), Copy));

  // Ways that do the same may still bring different values.
  const auto Calls = [](uint64_t Result) -> Value {
    return [=](Body &B) {
      B.call("work");
      return number(Result);
    };
  };
  EXPECT_FALSE(Chooses(Calls(1), Calls(1)));
  EXPECT_TRUE(Chooses(Calls(1), Calls(2)));
  EXPECT_FALSE(Chooses(Calls(1), Calls(2), /*Stored=*/false));

  // One way need not have a block of its own, and a choice may lie in another.
  for (const bool Inner : {false, true})
    for (const uint64_t Last : {1, 2}) {
      Body B;
      branchOn(B, First);
      const int Then = B.block({0});
      const uint64_t Again = B.Address - Entry;
      int Way = Then;
      if (Inner) {
        branchOn(B, Second);
        Way = B.block({Then});
      }
      MedVar Joined;
      if (Inner) {
        B.block({0, Then, Way});
        Joined =
            B.join({{0, number(1)}, {Then, number(1)}, {Way, number(Last)}});
      } else {
        B.block({0, Then});
        Joined = B.join({{0, number(1)}, {Then, number(Last)}});
      }
      B.store(number(Variables), Joined);
      // The outer one decides whether the inner one looks.
      EXPECT_EQ(kept(B), Last == 2 ? Places{}
                         : Inner   ? Places{Again}
                                   : Places{0});
    }
}

TEST(MedProbingLoads, AChoiceAmongChoicesIsRead) {
  // `if (*p) { if (One) A; else B; } else { if (Other) A; else B; }`
  Body B;
  branchOn(B, First);
  const int Then = B.block({0});
  B.add(NdOp::COND_BR, none(), {number(0), Second});
  const int Else = B.block({0});
  B.add(NdOp::COND_BR, none(),
        {number(0), B.add(NdOp::INT_EQUAL, B.value(1), {Second, number(3)})});
  const int One = B.block({Then, Else});
  B.store(number(Variables), number(1));
  const int Other = B.block({Then, Else});
  B.store(number(Variables), number(2));
  B.block({One, Other});
  EXPECT_EQ(kept(B), Places{});
}

TEST(MedProbingLoads, AWayMayLeadThroughCodeBehindIt) {
  // The way to the store passes an empty block that stands after it.
  Body B;
  branchOn(B, First);
  const int Stores = B.block({});
  B.store(number(Variables), number(1));
  B.block({0, Stores});
  B.add(NdOp::RETURN, none(), {});
  const int Passes = B.block({0});
  B.Func.Blocks[Passes].Succs.push_back(Stores);
  B.Func.Blocks[Stores].Preds.push_back(Passes);
  EXPECT_EQ(kept({B.Func}, image()), Places{});
}

TEST(MedProbingLoads, WhatAJoinBringsIsRead) {
  // A handler starts with the value an instruction it guards left.
  for (const bool Exceptional : {false, true}) {
    Body B;
    const MedVar V = B.load(First);
    B.add(NdOp::COND_BR, none(), {number(0), Second});
    const int Then = B.block({0});
    B.block({0, Then});
    const MedVar Joined =
        B.join({{0, Exceptional ? number(1) : V}, {Then, number(2)}});
    if (Exceptional)
      B.Func.Blocks[B.At].Phis.back().ExceptionalEntry = V;
    B.store(number(Variables), Joined);
    EXPECT_EQ(kept(B), Places{}) << Exceptional;
  }
}

TEST(MedProbingLoads, WhereAReadLooksIsRead) {
  // `q = *p ? a : b; g = 1; (void)*q;`
  Body B;
  branchOn(B, First);
  const int Then = B.block({0});
  B.block({0, Then});
  const MedVar Pointer = B.join({{0, Second}, {Then, number(Entry - 0x10)}});
  B.store(number(Variables), number(1));
  const uint64_t Look = B.Address - Entry;
  B.load(Pointer);
  EXPECT_EQ(kept(B), Places{Look});
}

TEST(MedProbingLoads, ADeepNestIsSettledAtOnce) {
  // `if (*p) if (*q) if (*r) ... store;` with more levels than there are
  // rounds.
  Body B;
  std::vector<int> Levels;
  for (size_t I = 0; I < limits::ir::kMaxLiveValueRounds + 10; ++I) {
    branchOn(B, B.plus(First, number(8 * I)));
    Levels.push_back(static_cast<int>(B.At));
    B.block({static_cast<int>(B.At)});
  }
  B.store(number(Variables), number(1));
  Levels.push_back(static_cast<int>(B.At));
  B.block({});
  for (const int Level : Levels) {
    B.Func.Blocks[Level].Succs.push_back(static_cast<int>(B.At));
    B.Func.Blocks[B.At].Preds.push_back(Level);
  }
  EXPECT_EQ(kept(B), Places{});
}

/// Leads the block back to \p To.
void goesBack(Body &B, int To) {
  B.Func.Blocks[To].Preds.push_back(static_cast<int>(B.At));
  B.Func.Blocks[B.At].Succs.push_back(To);
}

TEST(MedProbingLoads, ALoopWithoutAnEffectReadsNothing) {
  // `while (*p) Turn;`
  const auto Ends = [](const Way &Turn) {
    Body B;
    const int Head = B.block({0});
    branchOn(B, First);
    B.block({Head});
    Turn(B);
    goesBack(B, Head);
    B.block({Head});
    return !llvm::is_contained(kept(B), 0);
  };
  EXPECT_TRUE(Ends([](Body &B) { B.store(number(Variables), number(1)); }));
  // A compiler takes such a loop for finite, and leaves it out.
  EXPECT_FALSE(Ends([](Body &) {}));
  EXPECT_FALSE(Ends([](Body &B) { B.plus(Second, number(1)); }));

  // `do if (*p) One; else Other; while (Rest);`
  for (const uint64_t Last : {1, 2}) {
    Body B;
    const int Head = B.block({0});
    branchOn(B, First);
    const int Then = B.block({Head});
    B.store(number(Variables), number(1));
    const int Else = B.block({Head});
    B.store(number(Variables), number(Last));
    B.block({Then, Else});
    B.add(NdOp::COND_BR, none(), {number(0), Second});
    goesBack(B, Head);
    B.block({static_cast<int>(B.At)});
    EXPECT_EQ(kept(B), Last == 1 ? Places{0} : Places{});
  }
}

TEST(MedProbingLoads, ASwitchReadsNothingWhereItsCasesAreEqual) {
  // Without its table nothing says where a jump leads.
  enum class Table { None, Other, Analysis, Known };
  for (Table T : {Table::None, Table::Other, Table::Analysis, Table::Known})
    for (const uint64_t Last : {1, 2}) {
      Body B;
      const MedVar Target = B.load(First);
      JumpTable Jump;
      Jump.InsnAddr = B.Address + (T == Table::Other ? 4 : 0);
      Jump.AnalysisOnly = T == Table::Analysis;
      if (T != Table::None)
        B.Func.JumpTables.push_back(Jump);
      B.add(NdOp::INDIR_BR, none(), {Target});
      const int One = B.block({0});
      B.store(number(Variables), number(1));
      const int Other = B.block({0});
      B.store(number(Variables), number(Last));
      B.block({One, Other});
      EXPECT_EQ(kept(B), T == Table::Known && Last == 1 ? Places{0} : Places{});
    }
}

TEST(MedProbingLoads, ABranchOutOfTheFunctionIsAChoice) {
  // `if (*p) return other();` has one way that stays.
  for (const bool Leaves : {false, true}) {
    Body B;
    const MedVar Zero =
        B.add(NdOp::INT_EQUAL, B.value(1), {B.load(First), number(0)});
    B.add(NdOp::COND_BR, none(),
          {number(Leaves ? Entry + 0x800 : B.Address + 4), Zero});
    B.block({0});
    EXPECT_EQ(kept(B), Leaves ? Places{} : Places{0});
  }
}

TEST(MedProbingLoads, AChoiceWhetherToLookIsOne) {
  // `if (*q) (void)*p;` where only a pointer may be bad.
  for (const bool Pointer : {false, true}) {
    Body B;
    branchOn(B, Second);
    const int Then = B.block({0});
    const uint64_t Look = B.Address - Entry;
    B.load(Pointer ? First : number(Constants));
    B.block({0, Then});
    EXPECT_EQ(kept(B), Pointer ? Places{Look} : Places{0});
  }
}

TEST(MedProbingLoads, AnOperationThatIgnoresItsInputReadsNothing) {
  const auto Reads = [](NdOp Op, std::optional<MedVar> Other, bool Ahead) {
    Body B;
    const MedVar V = B.load(First);
    const MedVar W = Other.value_or(V);
    const MedVar Result =
        Ahead ? B.add(Op, B.value(), {W, V}) : B.add(Op, B.value(), {V, W});
    B.store(number(Variables), Result);
    return kept(B).empty();
  };
  for (const bool Ahead : {false, true}) {
    EXPECT_FALSE(Reads(NdOp::INT_MULT, number(0), Ahead));
    EXPECT_FALSE(Reads(NdOp::INT_AND, number(0), Ahead));
    EXPECT_FALSE(Reads(NdOp::INT_SUB, std::nullopt, Ahead));
    EXPECT_FALSE(Reads(NdOp::INT_XOR, std::nullopt, Ahead));
    EXPECT_TRUE(Reads(NdOp::INT_MULT, number(2), Ahead));
    EXPECT_TRUE(Reads(NdOp::INT_ADD, number(0), Ahead));
    EXPECT_TRUE(Reads(NdOp::INT_AND, std::nullopt, Ahead));
    EXPECT_TRUE(Reads(NdOp::INT_SUB, Second, Ahead));
    EXPECT_TRUE(Reads(NdOp::INT_XOR, number(0), Ahead));
  }
}

TEST(MedProbingLoads, AVariableNobodyReadsTakesItsValuesAlong) {
  // `do sum += *p; while (more);`
  for (const bool ReadBack : {false, true}) {
    Body B;
    B.Func.FrameSize = 0x40;
    const MedVar Sum = B.plus(StackPointer, number(uint64_t(-0x10)));
    B.store(Sum, number(0));
    const int Loop = B.block({0});
    const uint64_t Look = B.Address - Entry;
    const MedVar Value = B.load(First);
    B.store(Sum, B.plus(B.load(Sum), Value));
    B.add(NdOp::COND_BR, none(), {number(0), Second});
    goesBack(B, Loop);
    B.block({Loop});
    if (ReadBack)
      B.store(number(Variables), B.load(Sum));
    EXPECT_EQ(kept(B), ReadBack ? Places{} : Places{Look});
  }
}

TEST(MedProbingLoads, AVariableSetEitherWayChoosesWhatItGives) {
  // `if (*p) Local = 1; else Local = Last; g = Local;`
  for (const bool ReadBack : {false, true})
    for (const uint64_t Last : {1, 2}) {
      Body B;
      B.Func.FrameSize = 0x40;
      const MedVar Local = B.plus(StackPointer, number(uint64_t(-0x10)));
      const uint64_t Look = B.Address - Entry;
      branchOn(B, First);
      const int Then = B.block({0});
      B.store(Local, number(1));
      const int Else = B.block({0});
      B.store(Local, number(Last));
      B.block({Then, Else});
      const MedVar V = B.load(Local);
      if (ReadBack)
        B.store(number(Variables), V);
      EXPECT_EQ(kept(B), ReadBack && Last == 2 ? Places{} : Places{Look});
    }
}

TEST(MedProbingLoads, ARoutineReadsTheVariableItIsHanded) {
  for (const bool Handed : {false, true}) {
    Body B;
    B.Func.FrameSize = 0x40;
    const MedVar Local = B.plus(StackPointer, number(uint64_t(-0x10)));
    const uint64_t Look = B.Address - Entry;
    B.store(Local, B.load(First));
    B.call("work");
    B.Func.CallInfos.back().Args = {Handed ? Local : Second};
    EXPECT_EQ(kept(B), Handed ? Places{} : Places{Look});
  }
}

TEST(MedProbingLoads, ACallKeepsTheLowPartOfAVectorRegister) {
  // A Win64 callee gives XMM6 back, but not the upper half of YMM6.
  for (const uint16_t Preserved : {0, 16}) {
    Body B;
    const MedVar V = B.load(First, 32);
    B.call("work");
    MedCallClobber &Clobber = B.Func.CallClobbers.emplace_back();
    Clobber.Value = B.value(32);
    Clobber.PreservedInput = V;
    Clobber.PreservedPrefixSize = Preserved;
    EXPECT_EQ(kept(B), Preserved ? Places{} : Places{0});
  }
}

TEST(MedProbingLoads, ALeafKeepsItsVariablesInItsArgumentsWords) {
  // The four words above the return address are the function's own.
  for (const int64_t Slot : {8, 0x20, 0x28})
    for (const bool ReadBack : {false, true}) {
      Body B;
      const MedVar Local = B.plus(StackPointer, number(uint64_t(Slot)));
      const uint64_t Look = B.Address - Entry;
      B.store(Local, B.load(First));
      if (ReadBack)
        B.store(number(Variables), B.load(Local));
      EXPECT_EQ(kept(B), ReadBack || Slot == 0x28 ? Places{} : Places{Look})
          << Slot;
    }
}

/// Gives \p Parent a `__finally` that \p Callback runs with the address
/// 0x40 bytes below the parent's entry stack pointer.
void cleansUpWith(Body &Parent, Body &Callback, BinaryImage &Image) {
  Callback.Func.Entry = Entry + 0x800;
  SEHScopeRecord Scope;
  Scope.GuardedRange = {Entry, Entry + 0x100};
  Scope.Kind = SEHScopeKind::Finally;
  Scope.FilterOrFinallyVA = Callback.Func.Entry;
  ExceptionFunction &EH = Parent.Func.ExceptionMetadata.emplace();
  EH.CodeRange = Scope.GuardedRange;
  EH.Personality = ExceptionPersonality::CSpecificHandler;
  EH.SEH.emplace().Scopes = {Scope};
  Image.ExceptionMetadata.Functions.push_back(EH);
  Parent.Func.SEHTerminationFrameBytes[Callback.Func.Entry] = 0x40;
}

TEST(MedProbingLoads, OnlyAHandlerReadsTheFrameBesides) {
  // Every x64 function that moves the stack pointer has unwind data.
  enum class Handler {
    None,
    Guard,
    Unknown,
    Table,
    Reads,
    Cxx,
    Tables,
    Itanium
  };
  for (Handler H :
       {Handler::None, Handler::Guard, Handler::Unknown, Handler::Table,
        Handler::Reads, Handler::Cxx, Handler::Tables, Handler::Itanium}) {
    BinaryImage Image = image();
    Body B;
    B.Func.FrameSize = 0x40;
    const MedVar Local = B.plus(StackPointer, number(uint64_t(-0x10)));
    const uint64_t Look = B.Address - Entry;
    B.store(Local, B.load(First));
    B.add(NdOp::RETURN, none(), {});
    ExceptionFunction &EH = B.Func.ExceptionMetadata.emplace();
    EH.CodeRange = {Entry, Entry + 0x100};
    if (H == Handler::Guard)
      EH.Personality = ExceptionPersonality::GSHandlerCheck;
    if (H == Handler::Unknown)
      EH.Personality = ExceptionPersonality::Unknown;
    if (H == Handler::Cxx)
      EH.Personality = ExceptionPersonality::CxxFrameHandler3;
    if (H == Handler::Cxx || H == Handler::Tables)
      EH.Cxx.emplace();
    if (H == Handler::Itanium) {
      EH.Personality = ExceptionPersonality::GxxPersonalitySEH0;
      EH.Itanium.emplace();
    }
    Body Finally;
    if (H == Handler::Table || H == Handler::Reads) {
      Finally.store(number(Variables),
                    Finally.load(Finally.plus(
                        Second, number(H == Handler::Reads ? 0x30 : 0x20))));
      Finally.add(NdOp::RETURN, none(), {});
      cleansUpWith(B, Finally, Image);
    }
    EXPECT_EQ(kept({B.Func, Finally.Func}, Image),
              H == Handler::Unknown || H == Handler::Reads ||
                      H == Handler::Cxx || H == Handler::Tables
                  ? Places{}
                  : Places{Look})
        << static_cast<int>(H);
  }
}

TEST(MedProbingLoads, AHandlerMayKeepTheAddressOfTheFrame) {
  // Without optimization it stores its arguments in the words for them.
  enum class Keeps { InItsFrame, ForItself, ForOthers };
  for (Keeps K : {Keeps::InItsFrame, Keeps::ForItself, Keeps::ForOthers}) {
    BinaryImage Image = image();
    Body B, Finally;
    B.Func.FrameSize = 0x40;
    const MedVar Local = B.plus(StackPointer, number(uint64_t(-0x10)));
    const uint64_t Look = B.Address - Entry;
    B.store(Local, B.load(First));
    B.add(NdOp::RETURN, none(), {});
    const MedVar Word = Finally.plus(StackPointer, number(0x10));
    Finally.store(K == Keeps::ForOthers ? number(Variables) : Word, Second);
    if (K == Keeps::ForItself)
      Finally.store(number(Variables), Finally.load(Finally.plus(
                                           Finally.load(Word), number(0x30))));
    Finally.add(NdOp::RETURN, none(), {});
    cleansUpWith(B, Finally, Image);
    EXPECT_EQ(kept({B.Func, Finally.Func}, Image),
              K == Keeps::InItsFrame ? Places{Look} : Places{})
        << static_cast<int>(K);
  }
}

TEST(MedProbingLoads, ALongChainOfChoicesEndsSomewhere) {
  // Each choice only decides the one behind it, so that one round finds one.
  constexpr int Extra = 10;
  const auto Marked = [](int Choices) {
    Body B;
    MedVar State = Second;
    int Before = 0;
    for (int I = 0; I < Choices; ++I) {
      const MedVar Value = B.load(B.plus(First, number(uint64_t(8 * I))));
      B.add(NdOp::COND_BR, none(),
            {number(0), B.add(NdOp::INT_EQUAL, B.value(1), {State, Value})});
      const int Then = B.block({Before});
      const int After = B.block({Before, Then});
      State = B.join({{Before, number(1)}, {Then, number(2)}});
      Before = After;
    }
    B.store(number(Variables), State);
    return kept(B).size();
  };
  EXPECT_EQ(Marked(Extra), 0u);
  EXPECT_EQ(Marked(int(limits::ir::kMaxLiveValueRounds) + Extra),
            size_t{Extra});
}

TEST(MedProbingLoads, AWriteOfWhatIsThereIsATouch) {
  // `*p = *p` asks whether the page can be written.
  for (const char *Shape : {"same", "anew", "reloaded", "copy", "narrower"}) {
    SCOPED_TRACE(Shape);
    const std::string S = Shape;
    Body B;
    // Without optimization the pointer itself is read for each access.
    const auto Reloaded = [&] {
      return B.load(B.plus(StackPointer, number(0x30)));
    };
    const MedVar Address = S == "anew"       ? B.plus(First, number(8))
                           : S == "reloaded" ? Reloaded()
                                             : First;
    const MedVar Value = B.load(Address, S == "narrower" ? 4 : 8);
    const MedVar Whole =
        S == "narrower" ? B.add(NdOp::INT_ZEXT, B.value(), {Value}) : Value;
    const MedVar To = S == "anew"       ? B.plus(First, number(8))
                      : S == "reloaded" ? Reloaded()
                      : S == "copy"     ? Second
                                        : First;
    const uint64_t Store = B.Address - Entry;
    B.store(To, Whole);
    EXPECT_EQ(kept(B),
              S == "copy" || S == "narrower" ? Places{} : Places{Store});
  }
}

TEST(MedProbingLoads, AWriteBackAfterACallRestores) {
  // `saved = p->field; f(p); p->field = saved;` needs its write anyway.
  for (bool AlwaysCalls : {false, true}) {
    Body B;
    const MedVar Value = B.load(First);
    if (AlwaysCalls) {
      B.call("sub_140009000");
    } else {
      const int Then = B.block({0});
      B.call("sub_140009000");
      B.block({0, Then});
    }
    const uint64_t Store = B.Address - Entry;
    B.store(First, Value);
    EXPECT_EQ(kept(B), AlwaysCalls ? Places{} : Places{Store});
  }
}

TEST(MedProbingLoads, ATouchOfAnOwnVariableSaysNothing) {
  for (va_t Address : {Constants, Variables}) {
    Body B;
    B.store(number(Address), B.load(number(Address)));
    // Constants cannot be written.
    EXPECT_EQ(kept(B), Address == Constants ? Places{4} : Places{});
  }
  Body B;
  const MedVar Slot = B.plus(StackPointer, number(0x20));
  B.store(Slot, B.load(Slot));
  EXPECT_EQ(kept(B), Places{});
}

} // namespace
