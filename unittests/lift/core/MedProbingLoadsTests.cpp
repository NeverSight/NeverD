//===- MedProbingLoadsTests.cpp - Loads that matter for their fault ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedProbingLoads.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionWindowsEH.h"
#include "neverd/loader/LanguageEHGo.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace neverd;

constexpr va_t Entry = 0x140001000;
constexpr va_t Constants = 0x140002000;
constexpr va_t Variables = 0x140003000;

MedVar reg(int Id, uint64_t RegOff, int Version) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.TheArch = Arch::X64;
  V.Id = Id;
  V.SSAVer = Version;
  V.Size = 8;
  V.RegOff = RegOff;
  return V;
}

enum : int { kSP = 1, kFP, kFirst, kSecond, kOther, kResult };

const MedVar StackPointer = reg(kSP, reg::RSP, 0);
const MedVar FramePointer = reg(kFP, reg::RBP, 0);
/// The first two arguments of a Win64 function.
const MedVar First =
    reg(kFirst, getTargetRegInfo(Arch::X64).Win64ParamRegs[0], 0);
const MedVar Second =
    reg(kSecond, getTargetRegInfo(Arch::X64).Win64ParamRegs[1], 0);

MedVar number(uint64_t Value) { return MedVar::makeConst(Value, 8); }

MedVar none() {
  MedVar V;
  V.Id = -1;
  return V;
}

/// A function under construction. Each operation is an instruction of its own
/// unless SameInstruction is set.
struct Body {
  MedFunc Func;
  size_t At = 0;
  int Values = 100;
  va_t Address = Entry;
  bool SameInstruction = false;

  Body() {
    Func.Entry = Entry;
    Func.CC = CallingConv::Win64;
    Func.ReturnsNoValue = true;
    block({});
  }

  /// Start a block that \p Preds go on to.
  int block(std::initializer_list<int> Preds) {
    MedBlock Block;
    Block.Id = static_cast<int>(Func.Blocks.size());
    Block.StartAddr = Address;
    Block.Preds = Preds;
    for (int Pred : Preds)
      Func.Blocks[Pred].Succs.push_back(Block.Id);
    Func.Blocks.push_back(std::move(Block));
    At = Func.Blocks.size() - 1;
    return static_cast<int>(At);
  }

  MedVar value(uint16_t Size = 8) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.TheArch = Arch::X64;
    V.Id = Values++;
    V.SSAVer = 1;
    V.Size = Size;
    return V;
  }

  MedVar add(NdOp Opcode, MedVar Output, std::initializer_list<MedVar> Inputs) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    Op.Addr = SameInstruction ? Address - 4 : Address;
    if (!SameInstruction)
      Address += 4;
    for (const MedVar &Input : Inputs)
      Op.addInput(Input);
    Func.Blocks[At].Ops.push_back(std::move(Op));
    return Output;
  }

  MedVar load(const MedVar &From, uint16_t Size = 8) {
    return add(NdOp::LOAD, value(Size), {From});
  }
  void store(const MedVar &To, const MedVar &Value) {
    add(NdOp::STORE, none(), {To, Value});
  }
  MedVar plus(const MedVar &Base, const MedVar &Offset) {
    return add(NdOp::INT_ADD, value(), {Base, Offset});
  }
  MedVar call(const std::string &Name) {
    const MedVar Result = reg(kResult, x86reg::RAX, Values++);
    add(NdOp::CALL, Result, {number(0x140009000)});
    MedCallInfo Call;
    Call.BlockId = static_cast<int>(At);
    Call.OpIdx = static_cast<int>(Func.Blocks[At].Ops.size()) - 1;
    Call.TargetAddr = 0x140009000;
    Call.TargetName = Name;
    Func.CallInfos.push_back(std::move(Call));
    return Result;
  }
  MedVar join(std::initializer_list<std::pair<int, MedVar>> Incoming) {
    PhiNode Phi;
    Phi.Output = value();
    Phi.Args = Incoming;
    Func.Blocks[At].Phis.push_back(Phi);
    return Phi.Output;
  }
};

Segment segment(va_t VA, SegmentFlags Flags) {
  Segment Result;
  Result.VA = VA;
  Result.Size = Result.FileSz = 0x1000;
  Result.Data.assign(0x1000, 0);
  Result.Flags = Flags;
  return Result;
}

BinaryImage image(BinaryFormat Format = BinaryFormat::COFF) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = Format;
  Image.Bits = Bitness::Bits64;
  Image.Segments.push_back(
      segment(Entry, SegmentFlags::Readable | SegmentFlags::Executable));
  Image.Segments.push_back(segment(Constants, SegmentFlags::Readable));
  Image.Segments.push_back(
      segment(Variables, SegmentFlags::Readable | SegmentFlags::Writable));
  return Image;
}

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
  for (bool OtherBlock : {false, true})
    for (bool Replaced : {false, true}) {
      Body B;
      B.Func.ReturnsNoValue = false;
      // `ldr w0, [x8]` also clears the upper half.
      const MedVar Word = B.add(NdOp::LOAD, Result(1, 4), {First});
      B.add(NdOp::INT_ZEXT, Result(1, 8), {Word});
      if (Replaced)
        B.add(NdOp::COPY, Result(2, 8), {number(1)});
      if (OtherBlock) {
        B.block({0});
        B.block({1});
      }
      EXPECT_EQ(kept(B, Image), Replaced ? Places{0} : Places{});
    }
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
