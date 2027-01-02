//===- MedPrologueSavesTests.cpp - Callee-save prologue storage ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallReturnReads.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedFrameRegions.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/ReadUnknownArgument.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionEncoding.h"
#include "neverd/loader/ExceptionPersonality.h"
#include "neverd/loader/ExceptionWindowsEH.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace neverd;

enum : int { kSP = 1, kRBX = 2, kRCX = 3 };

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
MedVar sp(int Version) { return reg(kSP, reg::RSP, Version); }
MedVar rbx(int Version) { return reg(kRBX, reg::RBX, Version); }
MedVar rcx(int Version) {
  return reg(kRCX, getTargetRegInfo(Arch::X64).Win64ParamRegs[0], Version);
}

MedVar temp(int Id) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.TheArch = Arch::X64;
  V.Id = Id;
  V.SSAVer = 1;
  V.Size = 8;
  return V;
}

MedVar none() {
  MedVar V;
  V.Id = -1;
  return V;
}

MedOp op(NdOp Opcode, MedVar Output, std::initializer_list<MedVar> Inputs) {
  MedOp Result;
  Result.Opcode = Opcode;
  Result.Output = Output;
  for (const MedVar &Input : Inputs)
    Result.addInput(Input);
  return Result;
}

TEST(ARMSourceFrames, FormattedForwardingReadsOnlyTheProvenArgumentWords) {
  enum class Shape {
    Forward,
    WrongSlot,
    OtherRuntime,
    Mutable,
    Plain,
    Escapes,
    Unspecified,
    Wide,
    Read,
    Extra
  };
  for (Shape S : {Shape::Forward, Shape::WrongSlot, Shape::OtherRuntime,
                  Shape::Mutable, Shape::Plain, Shape::Escapes,
                  Shape::Unspecified, Shape::Wide, Shape::Read, Shape::Extra}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Image;
    Image.Arch = Arch::ARM;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits32;
    auto &Text = Image.Segments.emplace_back();
    Text.VA = 0x5100;
    Text.Flags = SegmentFlags::Readable;
    const bool Plain = S == Shape::Plain || S == Shape::Escapes;
    if (Plain || S == Shape::Mutable)
      Text.Flags = Text.Flags | SegmentFlags::Writable;
    const std::string Format = S == Shape::Wide ? "%lld"
                               : Plain          ? "hello"
                                                : "n=%d";
    Text.Data.assign(Format.begin(), Format.end());
    Text.Data.push_back(0);
    Text.Size = Text.FileSz = Text.Data.size();
    auto &Data = Image.Sections.emplace_back();
    Data.Flags = Text.Flags;
    Data.VA = Text.VA;
    Data.Size = Text.Size;
    auto &Print = Image.Imports.emplace_back();
    Print.Module = S == Shape::OtherRuntime ? "other.dll" : "ucrtbase.dll";
    Print.Name = "__stdio_common_vfprintf";
    Print.IATAddr = 0x6200;

    std::vector<MedFunc> Funcs(3);
    Funcs.reserve(4);
    auto &Caller = Funcs[0];
    auto &Wrapper = Funcs[1];
    auto &Helper = Funcs[2];
    auto Word = [](uint64_t Offset) { return MedVar::makeConst(Offset, 4); };
    auto Register = [](int Id, uint64_t Offset) {
      MedVar V = reg(Id, Offset, 0);
      V.Size = 4;
      V.TheArch = Arch::ARM;
      return V;
    };
    MedVar SP = Register(10, armreg::SP);
    MedVar FormatAddress = Word(Text.VA);
    std::vector<MedVar> Inputs;
    std::vector<MedVar> Slots;
    for (int I = 0; I < 4; ++I) {
      Inputs.push_back(Register(I, 4 * I));
      auto V = temp(20 + I);
      V.Size = 4;
      V.TheArch = Arch::ARM;
      Slots.push_back(V);
    }
    for (auto *F : {&Wrapper, &Helper}) {
      F->Entry = F == &Wrapper ? 0x1200 : 0x1300;
      F->CompleteLiftCoverage = true;
      auto &B = F->Blocks.emplace_back();
      B.Id = 0;
      B.StartAddr = F->Entry;
      for (auto V : Inputs) {
        V.Kind = MedVar::Param;
        F->Params.push_back(V);
      }
    }
    Wrapper.IsVariadic = true;
    Wrapper.VariadicFirstRegister = 0;
    auto &Ops = Wrapper.Blocks.front().Ops;
    for (unsigned I = 0; I < Inputs.size(); ++I) {
      Ops.push_back(op(NdOp::INT_SUB, Slots[I], {SP, Word(16 - 4 * I)}));
      Ops.push_back(op(NdOp::STORE, none(), {Slots[I], Inputs[I]}));
    }
    if (S == Shape::Read)
      Ops.push_back(op(NdOp::STORE, none(), {Word(0x8100), Inputs[3]}));
    auto &Forward = Wrapper.CallInfos.emplace_back();
    Forward.BlockId = 0;
    Forward.OpIdx = Ops.size();
    Forward.TargetAddr = Helper.Entry;
    Forward.Args = {Word(0), Inputs[0], Word(0),
                    Slots[S == Shape::WrongSlot ? 2 : 1]};
    Ops.push_back(op(NdOp::CALL, none(), {Word(Helper.Entry)}));
    Ops.push_back(op(NdOp::RETURN, none(), {}));
    auto &Sink = Helper.CallInfos.emplace_back();
    Sink.BlockId = 0;
    Sink.OpIdx = 0;
    Sink.IsIndirect = true;
    Sink.TargetName = Print.Name;
    Sink.TargetAddr = Print.IATAddr;
    Sink.Args = {MedVar::makeConst(0, 8), Inputs[0], Inputs[1], Inputs[2],
                 Inputs[3]};
    Helper.Blocks.front().Ops = {
        op(NdOp::INDIR_CALL, none(), {Word(Print.IATAddr)}),
        op(NdOp::RETURN, none(), {})};
    auto &Use = Caller.CallInfos.emplace_back();
    Use.TargetAddr = Wrapper.Entry;
    Use.IntegerRegisterArgCount = 4;
    Use.Args = {FormatAddress, Word(37), MedVar::makeUnspecified(4, Arch::ARM),
                Word(9)};
    if (S == Shape::Extra)
      Use.Args.push_back(Word(8));
    // The middle routine has no incoming read of r2. Recovery promoted
    // it solely to pass a word of the printf register save area. Preserve
    // a real setup, and any other use of the promoted position.
    Caller.Entry = 0x1400;
    Caller.CompleteLiftCoverage = true;
    Caller.Blocks.emplace_back().Id = 0;
    Caller.Blocks.front().StartAddr = Caller.Entry;
    Caller.Blocks.front().Ops.push_back(
        op(NdOp::CALL, none(), {Word(Wrapper.Entry)}));
    Use.OpIdx = Use.BlockId = 0;
    MedVar Promoted = Inputs[2];
    Promoted.Kind = MedVar::Param;
    Promoted.Id = -1;
    Caller.Params = {Inputs[0], Inputs[1], Promoted};
    for (auto &P : Caller.Params)
      P.Kind = MedVar::Param;
    if (S != Shape::Unspecified)
      Use.Args[2] = Promoted;
    if (S == Shape::Escapes) {
      Caller.Blocks.front().Ops.push_back(
          op(NdOp::STORE, none(), {Word(0x8000), Promoted}));
    }
    auto &Outer = Funcs.emplace_back();
    Outer.Entry = 0x1500;
    auto &Block = Outer.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = Outer.Entry;
    auto Left = Inputs[2];
    Left.SSAVer = 4;
    Outer.CallClobbers.emplace_back().Value = Left;
    Outer.CallClobbers.back().CallSiteId = 1;
    for (const auto &Third : {Left, Word(91)}) {
      auto &Call = Outer.CallInfos.emplace_back();
      Call.TargetAddr = 0x1400;
      Call.Args = {Word(17), Word(19), Third};
      Call.IntegerRegisterArgCount = 3;
      Call.BlockId = 0;
      Call.OpIdx = Block.Ops.size();
      Block.Ops.push_back(op(NdOp::CALL, none(), {Word(0x1400)}));
    }
    // A selection keeps only the outer caller. The omitted bodies prove
    // exactly the same optional words, without changing any supplied value.
    std::vector<MedFunc> Selected{Outer};
    const auto Support = llvm::ArrayRef<MedFunc>(Funcs).drop_back();
    med_calling_conv_detail::bindOmittedPrintWords(Image, Selected, Support);
    const bool Optional =
        S == Shape::Forward || S == Shape::Extra || S == Shape::Plain;
    const auto Padding = MedVar::makeConst(0, sizeof(uint32_t),
                                           ConstantAddressProvenance::Scalar);
    EXPECT_EQ(Selected.front().CallInfos.front().Args[2],
              Optional ? Padding : Left);
    EXPECT_EQ(Selected.front().CallInfos.back().Args[2], Word(91));
    Selected.front() = Outer;
    med_calling_conv_detail::bindOmittedPrintWords(Image, Selected,
                                                   Support.drop_back());
    EXPECT_EQ(Selected.front().CallInfos.front().Args[2], Left);

    med_calling_conv_detail::boundSourcePrintCalls(Image, Funcs);
    finalizeVariadicCallees(Funcs, Image.Arch, Image.Format, {}, &Image);
    ASSERT_GE(Use.Args.size(), 4u);
    EXPECT_EQ(Use.Args[1], Word(37));
    const bool Proven =
        S == Shape::Forward || S == Shape::Extra || S == Shape::Unspecified;
    EXPECT_EQ(Use.Args[2].isConst(), Proven);
    EXPECT_EQ(Outer.CallInfos.back().Args[2], Word(91));
    EXPECT_EQ(Outer.CallInfos.front().Args[2].isConst(),
              (Proven && S != Shape::Unspecified) || S == Shape::Plain);
    if (Proven) {
      EXPECT_EQ(Use.Args[2].ConstVal, 0u);
      EXPECT_EQ(Use.Args.size(), 4u);
      EXPECT_EQ(Wrapper.VariadicOverflowCount, 0);
    }
  }
}

/// The printf Microsoft's compiler puts into a program, its helper and the
/// print routine of the runtime \p Runtime.  \p Formats are read-only text
/// unless \p Mutable.
struct Win64Print {
  static constexpr va_t Text = 0x140001000, Data = 0x140003000;
  static constexpr va_t Entry = Text, Helper = Text + 0x80;
  static constexpr va_t Options = Text + 0x100, Caller = Text + 0x200;

  explicit Win64Print(llvm::StringRef Format,
                      const char *Runtime = "ucrtbase.dll",
                      bool Mutable = false) {
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits64;
    Image.Base = 0x140000000;
    section(Text, 0x300, SegmentFlags::Readable | SegmentFlags::Executable);
    section(Data, 0x100,
            Mutable ? SegmentFlags::Readable | SegmentFlags::Writable
                    : SegmentFlags::Readable);
    for (const char *Name : {"__acrt_iob_func", "__stdio_common_vfprintf"}) {
      auto &I = Image.Imports.emplace_back();
      I.Module = Runtime;
      I.Name = Name;
      I.IATAddr = Data + 8 * (Image.Imports.size() - 1);
    }
    code(Entry, {0x48, 0x89, 0x4c, 0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10,
                 0x4c, 0x89, 0x44, 0x24, 0x18, 0x4c, 0x89, 0x4c, 0x24, 0x20,
                 0x53, 0x48, 0x83, 0xec, 0x20, 0xb9, 0x01, 0x00, 0x00, 0x00,
                 0x48, 0x8d, 0x5c, 0x24, 0x38, 0xff, 0x15});
    relative(Data);
    code({0x48, 0x8b, 0x54, 0x24, 0x30, 0x4c, 0x8b, 0xcb, 0x48, 0x8b, 0xc8,
          0x45, 0x33, 0xc0, 0xe8});
    relative(Helper);
    code({0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3});
    code(Helper,
         {0x40, 0x53, 0x55, 0x56, 0x57, 0x48, 0x83, 0xec, 0x38, 0x49, 0x8b,
          0xd9, 0x49, 0x8b, 0xf8, 0x48, 0x8b, 0xf2, 0x48, 0x8b, 0xe9, 0xe8});
    relative(Options);
    code({0x4c, 0x8b, 0xcf, 0x48, 0x89, 0x5c, 0x24, 0x20, 0x4c, 0x8b, 0xc6,
          0x48, 0x8b, 0xd5, 0x48, 0x8b, 0x08, 0xff, 0x15});
    relative(Data + 8);
    code({0x48, 0x83, 0xc4, 0x38, 0x5f, 0x5e, 0x5d, 0x5b, 0xc3});
    code(Options, {0x48, 0x8d, 0x05});
    relative(Data + 0x10);
    code({0xc3});
    llvm::copy(Format, Image.Segments[1].Data.begin() + 0x20);
  }

  /// The operands of a call that passes the format and \p Rest, as its
  /// description and its operation give them after the pass.
  std::vector<MedVar> pass(std::initializer_list<MedVar> Rest) {
    std::vector<MedFunc> Funcs(1);
    MedFunc &F = Funcs.front();
    F.Entry = Caller;
    F.CompleteLiftCoverage = true;
    MedBlock &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.StartAddr = Caller;
    MedCallInfo &Call = F.CallInfos.emplace_back();
    Call.BlockId = Call.OpIdx = 0;
    Call.TargetAddr = Entry;
    Call.Args = {MedVar::makeConst(Data + 0x20, 8)};
    Call.Args.insert(Call.Args.end(), Rest);
    MedOp Op = op(NdOp::CALL, none(), {MedVar::makeConst(Entry, 8)});
    for (const MedVar &Arg : Call.Args)
      Op.addInput(Arg);
    Op.CalleeRegisterArgs = static_cast<int8_t>(Call.Args.size());
    B.Ops.push_back(std::move(Op));
    for (const uint64_t Register : {x86reg::RDX, x86reg::R8, x86reg::R9}) {
      MedCallClobber &Clobber = F.CallClobbers.emplace_back();
      Clobber.Value = left(Register);
      Clobber.CallSiteId = 1;
    }
    med_calling_conv_detail::boundSourcePrintCalls(Image, Funcs);
    const MedOp &Now = F.Blocks.front().Ops.front();
    EXPECT_EQ(Now.CalleeRegisterArgs, static_cast<int>(Call.Args.size()));
    EXPECT_EQ(Now.NumInputs, Call.Args.size() + 1);
    for (size_t I = 0; I + 1 < Now.NumInputs && I < Call.Args.size(); ++I)
      EXPECT_EQ(Now.Inputs[I + 1], Call.Args[I]) << I;
    return {Call.Args.begin() + 1, Call.Args.end()};
  }

  /// What an earlier call left in \p Register.
  static MedVar left(uint64_t Register) {
    return reg(static_cast<int>(Register), Register, 4);
  }

  BinaryImage Image;

private:
  void section(va_t Address, size_t Size, SegmentFlags Flags) {
    auto &Segment = Image.Segments.emplace_back();
    Segment.VA = Address;
    Segment.Size = Segment.FileSz = Size;
    Segment.Flags = Flags;
    Segment.Data.resize(Size);
    auto &Section = Image.Sections.emplace_back();
    Section.VA = Address;
    Section.Size = Size;
    Section.Flags = Flags;
  }
  void code(va_t Address, std::initializer_list<uint8_t> Bytes) {
    At = Address;
    code(Bytes);
  }
  void code(std::initializer_list<uint8_t> Bytes) {
    llvm::copy(Bytes, Image.Segments[0].Data.begin() + (At - Text));
    At += Bytes.size();
  }
  void relative(va_t Target) {
    llvm::support::endian::write32le(&Image.Segments[0].Data[At - Text],
                                     static_cast<uint32_t>(Target - (At + 4)));
    At += 4;
  }

  va_t At = 0;
};

void addWin64VariadicRegisters(MedFunc &F) {
  F.IsVariadic = true;
  F.VariadicFirstRegister = 1;
  int Id = 0;
  for (uint64_t R : getTargetRegInfo(Arch::X64)
                        .integerArgumentLayout(BinaryFormat::COFF)
                        .Registers) {
    MedVar P = reg(++Id, R, 0);
    P.Kind = MedVar::Param;
    F.Params.push_back(P);
  }
}

TEST(Win64VariadicCalls, EachJumpTakesOnlyItsOwnOverflowWords) {
  enum class Shape {
    Jump,
    Across,
    StoreBeforeJump,
    WrongEdge,
    WrongAddress,
    DuplicateAddress,
    Exceptional,
    Disconnected,
    LowByte,
    LowWord,
    WordBeforeJump,
    RepeatedDefinition,
    ReversedDefinition,
    UnrelatedSlice,
    WrongSlice,
    WrongSource,
    DifferentInput,
    MissingSlice,
    Alone,
    EntryCopies,
    NoEntryCopy,
    OtherVersion,
    Constant,
    Call,
    Store,
    OtherParam,
    Narrow,
    OtherRegister,
    OtherTarget,
    DifferentSuffix,
    Cycle,
    Indirect
  };
  for (bool TargetFirst : {false, true})
    for (Shape S : {Shape::Jump,
                    Shape::Across,
                    Shape::StoreBeforeJump,
                    Shape::WrongEdge,
                    Shape::WrongAddress,
                    Shape::DuplicateAddress,
                    Shape::Exceptional,
                    Shape::Disconnected,
                    Shape::LowByte,
                    Shape::LowWord,
                    Shape::WordBeforeJump,
                    Shape::RepeatedDefinition,
                    Shape::ReversedDefinition,
                    Shape::UnrelatedSlice,
                    Shape::WrongSlice,
                    Shape::WrongSource,
                    Shape::DifferentInput,
                    Shape::MissingSlice,
                    Shape::Alone,
                    Shape::EntryCopies,
                    Shape::NoEntryCopy,
                    Shape::OtherVersion,
                    Shape::Constant,
                    Shape::Call,
                    Shape::Store,
                    Shape::OtherParam,
                    Shape::Narrow,
                    Shape::OtherRegister,
                    Shape::OtherTarget,
                    Shape::DifferentSuffix,
                    Shape::Cycle,
                    Shape::Indirect}) {
      SCOPED_TRACE(TargetFirst);
      SCOPED_TRACE(static_cast<int>(S));
      std::vector<MedFunc> Funcs(3);
      auto &Target = Funcs[TargetFirst ? 0 : 1];
      auto &Through = Funcs[TargetFirst ? 1 : 0];
      auto &Caller = Funcs[2];
      Target.Entry = 0x1000;
      Through.Entry = 0x2000;
      Caller.Entry = 0x3000;
      const auto Word = [](uint64_t V) { return MedVar::makeConst(V, 8); };
      addWin64VariadicRegisters(Target);
      addWin64VariadicRegisters(Through);
      if (S == Shape::DifferentSuffix)
        Target.VariadicFirstRegister = 2;
      if (S == Shape::Cycle) {
        // Two jumps without a prologue cannot prove each other's suffix.
        auto &Back = Target.Blocks.emplace_back();
        Back.Id = 0;
        Back.Ops.push_back(op(NdOp::CALL, none(), {Word(Through.Entry)}));
        Back.Ops.back().IsTailCall = true;
        auto &Again = Target.CallInfos.emplace_back();
        Again.BlockId = Back.Id;
        Again.OpIdx = 0;
        Again.TargetAddr = Through.Entry;
        Again.Args.assign(Target.Params.begin(), Target.Params.end());
      }
      const bool BeforeJump =
          S == Shape::WordBeforeJump || S == Shape::RepeatedDefinition ||
          S == Shape::ReversedDefinition || S == Shape::UnrelatedSlice;
      const bool Split = BeforeJump || S == Shape::Across ||
                         S == Shape::StoreBeforeJump || S == Shape::WrongEdge ||
                         S == Shape::WrongAddress ||
                         S == Shape::DuplicateAddress ||
                         S == Shape::Exceptional || S == Shape::Disconnected;
      Through.Blocks.resize(Split ? 2 : 1);
      auto &B = Through.Blocks.back();
      B.Id = Split ? 1 : 0;
      B.StartAddr = Through.Entry;
      if (Split) {
        auto &First = Through.Blocks.front();
        First.Id = 0;
        First.StartAddr = Through.Entry;
        if (S != Shape::DuplicateAddress)
          B.StartAddr += 16;
        if (S == Shape::StoreBeforeJump)
          First.Ops.push_back(op(NdOp::STORE, none(), {sp(0), Word(4)}));
        First.Ops.push_back(
            op(NdOp::BRANCH, none(),
               {Word(B.StartAddr + (S == Shape::WrongAddress))}));
        if (S != Shape::Disconnected) {
          First.Succs = {B.Id};
          B.Preds = {S == Shape::WrongEdge ? B.Id : First.Id};
        }
        if (S == Shape::Exceptional)
          First.ExceptionalSuccs.emplace_back();
      }
      if (S == Shape::Store)
        B.Ops.push_back(op(NdOp::STORE, none(), {sp(0), Word(4)}));
      auto &Jump = Through.CallInfos.emplace_back();
      Jump.BlockId = B.Id;
      Jump.IsIndirect = S == Shape::Indirect;
      Jump.TargetAddr = Target.Entry;
      Jump.Args.assign(Through.Params.begin(), Through.Params.end());
      Jump.Args.front() = Word(5);
      // In SSA the arguments may still name registers, each seeded by
      // the entry copy of that parameter.
      if (S == Shape::EntryCopies || S == Shape::NoEntryCopy ||
          S == Shape::OtherVersion) {
        for (size_t I = 1; I < Jump.Args.size(); ++I) {
          auto &A = Jump.Args[I];
          A.Kind = MedVar::Reg;
          if (S != Shape::NoEntryCopy || I != 1)
            B.Ops.push_back(op(NdOp::COPY, A, {A}));
        }
        if (S == Shape::OtherVersion)
          ++Jump.Args.back().SSAVer;
      }
      if (S == Shape::OtherParam)
        ++Jump.Args.back().Id;
      if (S == Shape::Constant)
        Jump.Args.back() = Word(x86reg::R9);
      if (S == Shape::Narrow)
        Jump.Args.back().Size = 4;
      if (S == Shape::OtherRegister)
        Jump.Args.back().RegOff = x86reg::R8;
      if (BeforeJump || S == Shape::LowByte || S == Shape::LowWord ||
          S == Shape::WrongSlice || S == Shape::WrongSource ||
          S == Shape::DifferentInput || S == Shape::MissingSlice) {
        const unsigned N = BeforeJump || S == Shape::LowWord ? 2 : 1;
        auto High = temp(11);
        High.Size -= N;
        auto From = Jump.Args[S == Shape::WrongSource ? 1 : 2];
        if (S == Shape::DifferentInput)
          ++From.SSAVer;
        if (S != Shape::MissingSlice)
          B.Ops.push_back(op(NdOp::SUBBYTES, High,
                             {From, Word(S == Shape::WrongSlice ? 0 : N)}));
        Jump.Args[2] = temp(12);
        B.Ops.push_back(
            op(NdOp::CONCAT, Jump.Args[2], {High, MedVar::makeConst(90, N)}));
        if (BeforeJump) {
          auto &First = Through.Blocks.front().Ops;
          First.insert(First.begin(), B.Ops.begin(), B.Ops.end());
          B.Ops.clear();
          if (S == Shape::RepeatedDefinition)
            B.Ops.push_back(First[1]);
          if (S == Shape::ReversedDefinition)
            std::swap(First[0], First[1]);
          if (S == Shape::UnrelatedSlice) {
            auto Extra = First.front();
            ++Extra.Output.SSAVer;
            First.insert(First.begin(), Extra);
          }
        }
      }
      Jump.OpIdx = static_cast<int>(B.Ops.size());
      B.Ops.push_back(
          op(NdOp::CALL, none(),
             {Word(S == Shape::OtherTarget ? Caller.Entry : Target.Entry)}));
      B.Ops.back().IsTailCall = S != Shape::Call;

      // The jump receives two stack words. A separate call to the same
      // target needs three. Only the target has to spill them for va_arg.
      Caller.CallInfos.resize(2);
      Caller.CallInfos[0].TargetAddr = Through.Entry;
      Caller.CallInfos[0].Args = {Word(0), Word(1), Word(2),
                                  Word(3), Word(4), Word(5)};
      Caller.CallInfos[1].TargetAddr = Target.Entry;
      Caller.CallInfos[1].Args = {Word(6), Word(1), Word(2), Word(3),
                                  Word(4), Word(5), Word(6)};
      if (S == Shape::Alone)
        Caller.CallInfos.pop_back();
      finalizeVariadicCallees(Funcs, Arch::X64, BinaryFormat::COFF, {});
      ASSERT_EQ(Through.Params.size(), 6u);
      const unsigned Overflow = S == Shape::Alone ? 2 : 3;
      ASSERT_EQ(Target.Params.size(), 4u + Overflow);
      EXPECT_EQ(Target.VariadicOverflowCount, static_cast<int>(Overflow));
      if (S == Shape::Cycle) {
        const auto &Args = Target.CallInfos.front().Args;
        ASSERT_EQ(Args.size(), 6u);
        EXPECT_EQ(Args[4], Word(0));
        EXPECT_EQ(Args[5], Word(0));
      }
      if (Jump.IsIndirect) {
        EXPECT_EQ(Jump.Args.size(), 4u);
        continue;
      }
      ASSERT_EQ(Jump.Args.size(), 4u + Overflow);
      if (S != Shape::Alone)
        EXPECT_EQ(Jump.Args.back(), Word(0));
      if (S == Shape::Jump || S == Shape::Alone || S == Shape::EntryCopies ||
          S == Shape::Across || S == Shape::LowByte || S == Shape::LowWord ||
          S == Shape::WordBeforeJump) {
        EXPECT_EQ(Through.VariadicOverflowCount, 0);
        EXPECT_EQ(Jump.Args[4], Through.Params[4]);
        EXPECT_EQ(Jump.Args[5], Through.Params[5]);
      } else {
        EXPECT_EQ(Through.VariadicOverflowCount, 2);
        EXPECT_EQ(Jump.Args[4], Word(0));
        EXPECT_EQ(Jump.Args[5], Word(0));
      }
    }
}

TEST(Win64VariadicCalls, TwoJumpsPassTheOuterCallsWordsInAnyFunctionOrder) {
  // The outer call is the only source of the middle entry's last two
  // words. A wider call of the prologue does not enlarge either jump.
  std::vector<unsigned> Order = {0, 1, 2};
  do {
    SCOPED_TRACE(::testing::PrintToString(Order));
    std::vector<MedFunc> Funcs(4);
    auto &Outer = Funcs[Order[0]];
    auto &Middle = Funcs[Order[1]];
    auto &Target = Funcs[Order[2]];
    auto &Caller = Funcs.back();
    Target.Entry = 0x1000;
    Middle.Entry = 0x2000;
    Outer.Entry = 0x3000;
    Caller.Entry = 0x4000;
    for (auto *F : {&Target, &Middle, &Outer})
      addWin64VariadicRegisters(*F);
    const auto Word = [](uint64_t V) { return MedVar::makeConst(V, 8); };
    const auto Jump = [&](MedFunc &From, const MedFunc &To) {
      auto &B = From.Blocks.emplace_back();
      B.Id = 0;
      B.Ops.push_back(op(NdOp::CALL, none(), {Word(To.Entry)}));
      B.Ops.back().IsTailCall = true;
      auto &CI = From.CallInfos.emplace_back();
      CI.BlockId = B.Id;
      CI.OpIdx = 0;
      CI.TargetAddr = To.Entry;
      CI.Args.assign(From.Params.begin(), From.Params.end());
    };
    Jump(Outer, Middle);
    Jump(Middle, Target);
    const auto Call = [&](const MedFunc &F, unsigned N) {
      auto &CI = Caller.CallInfos.emplace_back();
      CI.TargetAddr = F.Entry;
      CI.Args.push_back(Word(N));
      for (unsigned I = 1; I <= N; ++I)
        CI.Args.push_back(Word(I));
    };
    Call(Outer, 6);
    Call(Middle, 4);
    Call(Target, 7);
    finalizeVariadicCallees(Funcs, Arch::X64, BinaryFormat::COFF, {});
    ASSERT_EQ(Target.Params.size(), 8u);
    EXPECT_EQ(Target.VariadicOverflowCount, 4);
    for (const auto *F : {&Outer, &Middle}) {
      ASSERT_EQ(F->Params.size(), 7u);
      EXPECT_EQ(F->VariadicOverflowCount, 0);
      const auto &Args = F->CallInfos.front().Args;
      ASSERT_EQ(Args.size(), F == &Outer ? 7u : 8u);
      for (unsigned I = 4; I < 7; ++I)
        EXPECT_EQ(Args[I], F->Params[I]);
    }
    EXPECT_EQ(Middle.CallInfos.front().Args.back(), Word(0));
    const auto &Short = Caller.CallInfos[1].Args;
    ASSERT_EQ(Short.size(), 7u);
    EXPECT_EQ(Short[4], Word(4));
    EXPECT_EQ(Short[5], Word(0));
    EXPECT_EQ(Short[6], Word(0));
  } while (std::next_permutation(Order.begin(), Order.end()));
}

TEST(Win64PrintCalls, AWordItsLiteralFormatReadsIsUnknown) {
  const MedVar Unknown = ReadUnknownArgument::make(8, Arch::X64);
  const MedVar Five = MedVar::makeConst(5, 8);
  const MedVar Zero =
      MedVar::makeConst(0, 8, ConstantAddressProvenance::Scalar);
  const MedVar RDX = Win64Print::left(x86reg::RDX);
  const MedVar R8 = Win64Print::left(x86reg::R8);
  const MedVar R9 = Win64Print::left(x86reg::R9);
  using Words = std::vector<MedVar>;

  // The call sets fewer words than the format converts, or none for a word
  // before the last it sets.
  Win64Print Two("%d of %d\n");
  EXPECT_EQ(Two.pass({}), Words({Unknown, Unknown}));
  EXPECT_EQ(Two.pass({Five}), Words({Five, Unknown}));
  EXPECT_EQ(Two.pass({RDX, Five}), Words({Unknown, Five}));
  EXPECT_EQ(Two.pass({Five, Five}), Words({Five, Five}));
  // Past the last conversion nothing reads what a register holds.
  EXPECT_EQ(Two.pass({Five, Five, R9}), Words({Five, Five, R9}));

  // A format that converts nothing reads none of them.
  Win64Print Plain("done\n");
  EXPECT_EQ(Plain.pass({}), Words());
  EXPECT_EQ(Plain.pass({RDX, R8, R9}), Words({Zero, Zero, Zero}));

  // Another library's routine may read its list as it likes, and text the
  // program can change may convert anything.
  EXPECT_EQ(Win64Print("%d\n", "other.dll").pass({}), Words());
  EXPECT_EQ(Win64Print("%d\n", "ucrtbase.dll", true).pass({}), Words());
}

TEST(ARMSourceFrames, OnlyAUniqueProvenHandlerFrameBindsARegister) {
  enum class Shape { Known, Missing, OtherOwner, Partial, Renamed, Unrelated };
  for (Shape S : {Shape::Known, Shape::Missing, Shape::OtherOwner,
                  Shape::Partial, Shape::Renamed, Shape::Unrelated}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Img;
    Img.Arch = Arch::ARM;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits32;
    std::vector<MedFunc> Funcs(2);
    MedFunc &Parent = Funcs.front(), &Handler = Funcs.back();
    Parent.Entry = 0x1000;
    Handler.Entry = 0x2000;
    ExceptionFunction EH;
    EH.CodeRange = {Parent.Entry, Parent.Entry + 0x40};
    SEHScopeRecord Scope;
    Scope.Kind = SEHScopeKind::Filter;
    Scope.GuardedRange = {Parent.Entry + 8, Parent.Entry + 16};
    Scope.FilterOrFinallyVA = Handler.Entry;
    if (S == Shape::Partial)
      Scope.ParseStatus = ExceptionParseStatus::Partial;
    EH.SEH.emplace().Scopes.push_back(Scope);
    Img.ExceptionMetadata.Functions.push_back(EH);
    if (S == Shape::OtherOwner) {
      EH.CodeRange = {0x3000, 0x3040};
      EH.SEH->Scopes.front().GuardedRange = {0x3008, 0x3010};
      Img.ExceptionMetadata.Functions.push_back(EH);
    }
    if (S != Shape::Missing) {
      auto &Frame = Parent.SEHFuncletRegisters[Handler.Entry][armreg::R7];
      Frame.ValueKind = SEHFuncletRegisterValue::Kind::EntryStackOffset;
      Frame.Offset = -100;
    }
    MedVar R7 = reg(7, armreg::R7, 0), R4 = reg(4, armreg::R4, 0);
    R7.TheArch = R4.TheArch = Arch::ARM;
    R7.Size = R4.Size = 4;
    MedVar Out = R7;
    if (S == Shape::Renamed)
      Out.SSAVer = 1;
    auto &Ops = Handler.Blocks.emplace_back().Ops;
    Ops.push_back(op(NdOp::COPY, Out, {R7}));
    Ops.push_back(op(NdOp::COPY, R4, {R4}));
    Ops.push_back(op(NdOp::LOAD, temp(20), {Out}));
    if (S == Shape::Unrelated)
      Img.Format = BinaryFormat::ELF;
    med_calling_conv_detail::bindARMSourceHandlerFrames(Img, Funcs);
    ASSERT_EQ(Ops.size(), 3u);
    if (S != Shape::Known) {
      EXPECT_TRUE(Handler.Params.empty());
      EXPECT_EQ(Ops[0].Opcode, NdOp::COPY);
      continue;
    }
    ASSERT_EQ(Handler.Params.size(), 2u);
    EXPECT_EQ(Handler.Params[0].RegOff, armreg::R0);
    EXPECT_EQ(Handler.Params[1].RegOff, armreg::R1);
    EXPECT_EQ(Ops[0].Output, R4);
    EXPECT_EQ(Ops[1].Opcode, NdOp::INT_SUB);
    EXPECT_EQ(Ops[1].Output, R7);
    ASSERT_EQ(Ops[1].NumInputs, 2u);
    EXPECT_EQ(Ops[1].Inputs[0].RegOff, armreg::R1);
    EXPECT_EQ(Ops[1].Inputs[1].ConstVal, 100u);
    EXPECT_EQ(Ops[2].Inputs[0], R7);
  }
}

TEST(ARMSourceFrames, ARepeatedFinallyStaysOnItsOwnerAndRemapsLocalExits) {
  enum class Shape {
    Shared,
    Absent,
    OtherRange,
    OtherHandler,
    Incomplete,
    Referenced
  };
  for (Shape S : {Shape::Shared, Shape::Absent, Shape::OtherRange,
                  Shape::OtherHandler, Shape::Incomplete, Shape::Referenced}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Img;
    Img.Arch = Arch::ARM;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits32;
    auto Finally = [](va_t Parent, va_t Child) {
      SEHScopeRecord Row;
      Row.GuardedRange = {Parent + 8, Parent + 16};
      Row.Kind = SEHScopeKind::Finally;
      Row.FilterOrFinallyVA = Row.HandlerVA = Child;
      return Row;
    };
    auto Body = [](va_t Entry, std::vector<SEHScopeRecord> Rows) {
      MedFunc Func;
      Func.Entry = Entry;
      auto &EH = Func.ExceptionMetadata.emplace();
      EH.Encoding = ExceptionEncoding::ARM32Unpacked;
      EH.Personality = ExceptionPersonality::CSpecificHandler;
      EH.CodeRange = {Entry, Entry + 0x40};
      EH.SEH.emplace().Scopes = std::move(Rows);
      return Func;
    };
    const auto Outer = Finally(0x1000, 0x2000);
    auto Inner = Finally(0x2000, 0x3000);
    std::vector<MedFunc> Funcs;
    Funcs.push_back(Body(0x1000, {Inner, Outer}));
    if (S == Shape::OtherRange)
      Inner.GuardedRange.End += 2;
    if (S == Shape::OtherHandler)
      Inner.FilterOrFinallyVA = Inner.HandlerVA = 0x4000;
    if (S == Shape::Incomplete)
      Inner.ParseStatus = ExceptionParseStatus::Partial;
    if (S != Shape::Absent)
      Funcs.push_back(Body(0x2000, {Inner}));
    for (const auto &Func : Funcs)
      Img.ExceptionMetadata.Functions.push_back(*Func.ExceptionMetadata);
    auto &Exit = Funcs[0].SEHLocalUnwindExits.emplace_back();
    Exit.CallAddr = Outer.GuardedRange.Begin;
    Exit.Handlers.push_back({Outer.HandlerVA, 1});
    if (S == Shape::Referenced)
      Exit.Handlers.push_back({Inner.HandlerVA, 0});
    med_calling_conv_detail::bindARMSourceHandlerFrames(Img, Funcs);
    const auto &Rows = Funcs[0].ExceptionMetadata->SEH->Scopes;
    ASSERT_EQ(Rows.size(), S == Shape::Shared ? 1u : 2u);
    EXPECT_EQ(Rows.back().HandlerVA, Outer.HandlerVA);
    EXPECT_EQ(Exit.Handlers.front().ScopeIndex, S == Shape::Shared ? 0u : 1u);
    EXPECT_EQ(Img.ExceptionMetadata.Functions[0].SEH->Scopes.size(), 2u);
    if (S != Shape::Absent)
      EXPECT_EQ(Funcs[1].ExceptionMetadata->SEH->Scopes.size(), 1u);
  }
}

TEST(ARMSourceFrames, NestedFinallyInheritsAnOuterRegisterNotItsOwnStack) {
  for (bool Shared : {false, true}) {
    SCOPED_TRACE(Shared);
    BinaryImage Img;
    Img.Arch = Arch::ARM;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits32;
    std::vector<MedFunc> Funcs(3);
    MedFunc &Parent = Funcs[0], &Outer = Funcs[1], &Inner = Funcs[2];
    Parent.Entry = 0x1000;
    Outer.Entry = 0x2000;
    Inner.Entry = 0x3000;
    auto AddScope = [&](va_t Owner, va_t Entry) {
      ExceptionFunction EH;
      EH.CodeRange = {Owner, Owner + 0x40};
      SEHScopeRecord Scope;
      Scope.Kind = SEHScopeKind::Finally;
      Scope.GuardedRange = {Owner + 8, Owner + 16};
      Scope.FilterOrFinallyVA = Entry;
      EH.SEH.emplace().Scopes.push_back(Scope);
      Img.ExceptionMetadata.Functions.push_back(EH);
    };
    AddScope(Parent.Entry, Outer.Entry);
    AddScope(Outer.Entry, Inner.Entry);
    if (Shared)
      AddScope(0x4000, Inner.Entry);
    using Kind = SEHFuncletRegisterValue::Kind;
    auto &Frame = Parent.SEHFuncletRegisters[Outer.Entry][armreg::R7];
    Frame.ValueKind = Kind::EntryStackOffset;
    Frame.Offset = -100;
    auto &Inherited = Outer.SEHFuncletRegisters[Inner.Entry][armreg::R7];
    Inherited.ValueKind = Kind::EntryRegister;
    Inherited.RegOff = armreg::R7;
    MedVar R7 = reg(7, armreg::R7, 0);
    R7.TheArch = Arch::ARM;
    R7.Size = 4;
    for (auto *Callback : {&Outer, &Inner}) {
      auto &Ops = Callback->Blocks.emplace_back().Ops;
      Ops.push_back(op(NdOp::COPY, R7, {R7}));
      Ops.push_back(op(NdOp::LOAD, temp(20), {R7}));
    }
    med_calling_conv_detail::bindARMSourceHandlerFrames(Img, Funcs);
    med_calling_conv_detail::exposeARMHandlerInputs(Img, Funcs);
    ASSERT_EQ(Outer.Params.size(), 2u);
    EXPECT_EQ(Outer.Params[1].RegOff, armreg::R1);
    EXPECT_EQ(Inherited.ValueKind, Kind::EntryArgument);
    EXPECT_EQ(Inherited.RegOff, armreg::R1);
    EXPECT_EQ(Inherited.Offset, -100);
    if (Shared) {
      EXPECT_TRUE(Inner.Params.empty());
      continue;
    }
    ASSERT_EQ(Inner.Params.size(), 2u);
    EXPECT_EQ(Inner.Params[0].RegOff, armreg::R0);
    EXPECT_EQ(Inner.Params[1].RegOff, armreg::R7);
    EXPECT_EQ(Inner.TypedParams[1].Name, "parent_R7");
  }
}

TEST(ARMSourceFrames, OnlyRuntimeEntriesExposeTheParentRegistersTheyRead) {
  enum class Shape {
    Catch,
    Cleanup,
    OrdinaryCall,
    Partial,
    Unlisted,
    Saved,
    Unwind,
    OtherDLL
  };
  for (Shape S :
       {Shape::Catch, Shape::Cleanup, Shape::OrdinaryCall, Shape::Partial,
        Shape::Unlisted, Shape::Saved, Shape::Unwind, Shape::OtherDLL}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Img;
    Img.Arch = Arch::ARM;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits32;
    std::vector<MedFunc> Funcs(2);
    MedFunc &Handler = Funcs.back();
    Handler.Entry = 0x2000;
    ExceptionFunction EH;
    EH.CodeRange = {0x1000, 0x1040};
    EH.Personality = ExceptionPersonality::CxxFrameHandler3;
    auto &Info = EH.Cxx.emplace();
    if (S == Shape::Cleanup) {
      auto &Action = Info.UnwindMap.emplace_back();
      Action.Kind = CxxUnwindAction::ActionKind::Direct;
      Action.ActionVA = Handler.Entry;
    } else if (S == Shape::Unwind || S == Shape::OtherDLL) {
      auto &Packed = Handler.ExceptionMetadata.emplace();
      Packed.CodeRange = {Handler.Entry, Handler.Entry + 0x20};
      Packed.Encoding = ExceptionEncoding::ARM32Packed;
      auto &Stub = Img.Imports.emplace_back();
      Stub.Name = "__jump_unwind";
      Stub.Module = S == Shape::Unwind ? "VCRUNTIME140.dll" : "app.dll";
      Stub.IATAddr = 0x5000;
      Img.Mode = InstructionMode::Thumb;
      auto &Code = Img.Segments.emplace_back();
      Code.VA = 0x4500;
      Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Code.Data.resize(12);
      Code.Size = Code.FileSz = Code.Data.size();
      Img.ImportStubIndices.emplace(Code.VA, 0);
      ASSERT_NE(Img.findImportStubAt(Code.VA), nullptr);
      Handler.CallInfos.emplace_back().TargetAddr = Code.VA;
    } else if (S != Shape::Unlisted) {
      Info.TryBlocks.emplace_back().Handlers.emplace_back().HandlerVA =
          Handler.Entry;
    }
    if (S == Shape::Partial)
      EH.ParseStatus = ExceptionParseStatus::Partial;
    Img.ExceptionMetadata.Functions.push_back(EH);
    if (S == Shape::OrdinaryCall)
      Funcs.front().Blocks.emplace_back().Ops.push_back(
          op(NdOp::CALL, none(), {MedVar::makeConst(Handler.Entry, 4)}));
    MedVar R7 = reg(7, armreg::R7, 0);
    R7.TheArch = Arch::ARM;
    R7.Size = 4;
    auto &Ops = Handler.Blocks.emplace_back().Ops;
    Ops.push_back(op(NdOp::COPY, R7, {R7}));
    if (S == Shape::Saved)
      Ops.push_back(op(NdOp::STORE, none(), {temp(20), R7}));
    else
      Ops.push_back(op(NdOp::LOAD, temp(20), {R7}));
    med_calling_conv_detail::exposeARMHandlerInputs(Img, Funcs);
    if (S != Shape::Catch && S != Shape::Cleanup && S != Shape::Unwind) {
      EXPECT_TRUE(Handler.Params.empty());
      continue;
    }
    ASSERT_EQ(Handler.Params.size(), 1u);
    ASSERT_EQ(Handler.TypedParams.size(), 1u);
    EXPECT_EQ(Handler.Params[0].RegOff, armreg::R7);
    EXPECT_EQ(Handler.TypedParams[0].Name, "parent_R7");
    EXPECT_EQ(Ops[0].Opcode, NdOp::COPY);
  }
}

TEST(ARMSourceFrames, Arm64OffsetsAreRelativeToTheProvenFramePointer) {
  enum class Shape {
    Below,
    Above,
    Missing,
    Constant,
    Ordinary,
    Dispatch,
    Relocatable
  };
  for (Shape S : {Shape::Below, Shape::Above, Shape::Missing, Shape::Constant,
                  Shape::Ordinary, Shape::Dispatch, Shape::Relocatable}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits64;
    Img.IsRelocatable = S == Shape::Relocatable;
    std::vector<MedFunc> Funcs(2);
    MedFunc &Parent = Funcs.front(), &Handler = Funcs.back();
    Parent.Entry = 0x1000;
    Handler.Entry = 0x2000;
    ExceptionFunction EH;
    EH.CodeRange = {Parent.Entry, Parent.Entry + 0x40};
    EH.Encoding = ExceptionEncoding::ARM64Unpacked;
    EH.Personality = ExceptionPersonality::CSpecificHandler;
    auto &Scope = EH.SEH.emplace().Scopes.emplace_back();
    Scope.Kind = SEHScopeKind::Filter;
    Scope.GuardedRange = {Parent.Entry + 8, Parent.Entry + 16};
    Scope.FilterOrFinallyVA = Handler.Entry;
    Img.ExceptionMetadata.Functions.push_back(EH);
    auto &Values = Parent.SEHFuncletRegisters[Handler.Entry];
    using Kind = SEHFuncletRegisterValue::Kind;
    if (S != Shape::Missing) {
      Values[a64reg::X29].ValueKind =
          S == Shape::Constant ? Kind::Constant : Kind::EntryStackOffset;
      Values[a64reg::X29].Offset = -0x20;
    }
    Values[a64reg::X19].ValueKind = Kind::EntryStackOffset;
    Values[a64reg::X19].Offset = S == Shape::Above ? -8 : -0x70;
    MedVar X19 = reg(19, a64reg::X19, 0);
    X19.TheArch = Arch::AArch64;
    X19.Size = 8;
    auto &Ops = Handler.Blocks.emplace_back().Ops;
    Ops.push_back(op(NdOp::COPY, X19, {X19}));
    Ops.push_back(op(NdOp::LOAD, temp(20), {X19}));
    if (S == Shape::Ordinary || S == Shape::Dispatch) {
      auto &Call = Parent.Blocks.emplace_back().Ops.emplace_back(
          op(NdOp::CALL, none(), {MedVar::makeConst(Handler.Entry, 8)}));
      Call.Addr = Parent.Entry + 8;
      auto &Exit = Parent.SEHLocalUnwindExits.emplace_back();
      Exit.CallAddr = S == Shape::Dispatch ? Call.Addr : Call.Addr + 4;
      Exit.Handlers.push_back({Handler.Entry, 0});
    }
    med_calling_conv_detail::bindARMSourceHandlerFrames(Img, Funcs);
    if (S != Shape::Below && S != Shape::Above && S != Shape::Dispatch) {
      EXPECT_TRUE(Handler.Params.empty());
      EXPECT_EQ(Ops.front().Opcode, NdOp::COPY);
      continue;
    }
    ASSERT_EQ(Handler.Params.size(), 2u);
    EXPECT_EQ(Handler.Params.back().RegOff, a64reg::X1);
    EXPECT_EQ(Ops.front().Opcode,
              S == Shape::Above ? NdOp::INT_ADD : NdOp::INT_SUB);
    EXPECT_EQ(Ops.front().Inputs[0], Handler.Params.back());
    EXPECT_EQ(Ops.front().Inputs[1].ConstVal,
              S == Shape::Above ? 0x18u : 0x50u);
  }
}

TEST(ARMSourceFrames, Arm64FinallyCanInheritOneGPRWithoutAFramePointer) {
  enum class Shape { Saved, TwoRegisters, Frame, Partial, Called };
  for (Shape S : {Shape::Saved, Shape::TwoRegisters, Shape::Frame,
                  Shape::Partial, Shape::Called}) {
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits64;
    std::vector<MedFunc> Funcs(2);
    MedFunc &Parent = Funcs.front(), &Handler = Funcs.back();
    Parent.Entry = 0x1000;
    Handler.Entry = 0x2000;
    auto &EH = Img.ExceptionMetadata.Functions.emplace_back();
    EH.CodeRange = {Parent.Entry, Parent.Entry + 0x40};
    EH.Encoding = ExceptionEncoding::ARM64Unpacked;
    EH.Personality = ExceptionPersonality::CSpecificHandler;
    auto &Scope = EH.SEH.emplace().Scopes.emplace_back();
    Scope.Kind = SEHScopeKind::Finally;
    Scope.GuardedRange = {Parent.Entry + 8, Parent.Entry + 16};
    Scope.FilterOrFinallyVA = Handler.Entry;
    if (S == Shape::Partial)
      Scope.ParseStatus = ExceptionParseStatus::Partial;
    auto &Values = Parent.SEHFuncletRegisters[Handler.Entry];
    auto &Held = Values[a64reg::X19];
    Held.ValueKind = SEHFuncletRegisterValue::Kind::EntryStackOffset;
    Held.Offset = -0x80;
    if (S == Shape::TwoRegisters)
      Values[a64reg::X20] = Held;
    if (S == Shape::Frame)
      Values[a64reg::X29] = Held;
    if (S == Shape::Called)
      Parent.Blocks.emplace_back().Ops.push_back(
          op(NdOp::CALL, none(), {MedVar::makeConst(Handler.Entry, 8)}));
    MedVar X19 = reg(19, a64reg::X19, 0);
    X19.TheArch = Arch::AArch64;
    X19.Size = 8;
    auto &Ops = Handler.Blocks.emplace_back().Ops;
    Ops.push_back(op(NdOp::COPY, X19, {X19}));
    Ops.push_back(op(NdOp::LOAD, temp(20), {X19}));
    med_calling_conv_detail::exposeARMHandlerInputs(Img, Funcs);
    if (S != Shape::Saved) {
      EXPECT_TRUE(Handler.Params.empty());
      continue;
    }
    ASSERT_EQ(Handler.Params.size(), 2u);
    EXPECT_EQ(Handler.Params[0].RegOff, a64reg::X0);
    EXPECT_EQ(Handler.Params[1].RegOff, a64reg::X19);
    EXPECT_EQ(Handler.TypedParams[1].Name, "parent_X19");
  }
}

// Neither owner needs to be in the selected functions. The two complete
// scope rows identify a nested termination handler, but they do not
// establish a stack offset for its inherited register.
TEST(ARMSourceFrames, Arm64NestedLeafRequiresASingleInheritedRegister) {
  enum class Shape {
    Nested,
    Single,
    Filter,
    Partial,
    Ambiguous,
    Two,
    Calls,
    Called,
    SaveOnly,
    Truncated,
    Declared
  };
  for (Shape S : {Shape::Nested, Shape::Single, Shape::Filter, Shape::Partial,
                  Shape::Ambiguous, Shape::Two, Shape::Calls, Shape::Called,
                  Shape::SaveOnly, Shape::Truncated, Shape::Declared}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits64;
    auto AddOwner = [&](va_t Entry, va_t Target) {
      auto &EH = Img.ExceptionMetadata.Functions.emplace_back();
      EH.CodeRange = {Entry, Entry + 0x40};
      EH.Encoding = ExceptionEncoding::ARM64Unpacked;
      EH.Personality = ExceptionPersonality::CSpecificHandler;
      auto &Scope = EH.SEH.emplace().Scopes.emplace_back();
      Scope.Kind = SEHScopeKind::Finally;
      Scope.GuardedRange = {Entry + 8, Entry + 16};
      Scope.FilterOrFinallyVA = Target;
      if (Entry == 0x1000 && S == Shape::Partial)
        Scope.ParseStatus = ExceptionParseStatus::Partial;
      if (Entry == 0x1000 && S == Shape::Filter)
        Scope.Kind = SEHScopeKind::Filter;
    };
    if (S != Shape::Single)
      AddOwner(0x1000, 0x2000);
    AddOwner(0x2000, 0x3000);
    if (S == Shape::Ambiguous)
      AddOwner(0x4000, 0x3000);
    std::vector<MedFunc> Funcs(2);
    MedFunc &Leaf = Funcs.back();
    Leaf.Entry = 0x3000;
    Leaf.CompleteLiftCoverage = S != Shape::Truncated;
    Leaf.SourceParametersBound = S == Shape::Declared;
    auto &Info = Leaf.ExceptionMetadata.emplace();
    Info.Encoding = ExceptionEncoding::ARM64Unpacked;
    Info.CodeRange = {Leaf.Entry, Leaf.Entry + 0x20};
    if (S == Shape::Calls)
      Leaf.CallInfos.emplace_back().IsIndirect = true;
    if (S == Shape::Called)
      Funcs.front().Blocks.emplace_back().Ops.push_back(
          op(NdOp::CALL, none(), {MedVar::makeConst(Leaf.Entry, 8)}));
    auto &Ops = Leaf.Blocks.emplace_back().Ops;
    MedVar X = reg(25, a64reg::X25, 0), Y = reg(26, a64reg::X26, 0);
    X.TheArch = Y.TheArch = Img.Arch;
    Ops.push_back(op(NdOp::COPY, X, {X}));
    if (S == Shape::Two) {
      Ops.push_back(op(NdOp::COPY, Y, {Y}));
      Ops.push_back(op(NdOp::LOAD, temp(21), {Y}));
    }
    if (S == Shape::SaveOnly)
      Ops.push_back(op(NdOp::STORE, none(), {temp(20), X}));
    else
      Ops.push_back(op(NdOp::LOAD, temp(20), {X}));
    med_calling_conv_detail::exposeARMHandlerInputs(Img, Funcs);
    if (S != Shape::Nested) {
      EXPECT_TRUE(Leaf.Params.empty());
      continue;
    }
    ASSERT_EQ(Leaf.Params.size(), 2u);
    ASSERT_EQ(Leaf.TypedParams.size(), 2u);
    EXPECT_EQ(Leaf.Params[0].RegOff, a64reg::X0);
    EXPECT_EQ(Leaf.Params[1].RegOff, a64reg::X25);
    EXPECT_EQ(Leaf.TypedParams[1].Name, "parent_X25");
  }
}

TEST(ARMSourceFrames, Arm64CxxOnlyExposesTheInheritedFrameAtRuntimeEntries) {
  for (bool Called : {false, true}) {
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits64;
    std::vector<MedFunc> Funcs(2);
    MedFunc &Handler = Funcs.back();
    Handler.Entry = 0x2000;
    auto &EH = Img.ExceptionMetadata.Functions.emplace_back();
    EH.CodeRange = {0x1000, 0x1040};
    EH.Encoding = ExceptionEncoding::ARM64Unpacked;
    EH.Personality = ExceptionPersonality::CxxFrameHandler3;
    EH.Cxx.emplace()
        .TryBlocks.emplace_back()
        .Handlers.emplace_back()
        .HandlerVA = Handler.Entry;
    if (Called)
      Funcs.front().Blocks.emplace_back().Ops.push_back(
          op(NdOp::CALL, none(), {MedVar::makeConst(Handler.Entry, 8)}));
    MedVar FP = reg(29, a64reg::X29, 0);
    FP.TheArch = Arch::AArch64;
    FP.Size = 8;
    auto &Ops = Handler.Blocks.emplace_back().Ops;
    Ops.push_back(op(NdOp::COPY, FP, {FP}));
    Ops.push_back(op(NdOp::LOAD, temp(20), {FP}));
    med_calling_conv_detail::exposeARMHandlerInputs(Img, Funcs);
    if (Called) {
      EXPECT_TRUE(Handler.Params.empty());
      continue;
    }
    ASSERT_EQ(Handler.Params.size(), 1u);
    EXPECT_EQ(Handler.Params.front().RegOff, a64reg::X29);
    EXPECT_EQ(Handler.Params.front().Size, 8u);
  }
}

TEST(ARMSourceFrames, Arm64StandaloneUnwindReadsOnlyInheritedRegisters) {
  enum class Shape {
    Inherited,
    Volatile,
    PreservedOnly,
    OrdinaryCall,
    Indirect,
    OtherDLL,
    Incomplete,
    Relocatable
  };
  for (Shape S : {Shape::Inherited, Shape::Volatile, Shape::PreservedOnly,
                  Shape::OrdinaryCall, Shape::Indirect, Shape::OtherDLL,
                  Shape::Incomplete, Shape::Relocatable}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Format = BinaryFormat::COFF;
    Img.Bits = Bitness::Bits64;
    Img.IsRelocatable = S == Shape::Relocatable;
    auto &Stub = Img.Imports.emplace_back();
    Stub.Name = "_local_unwind";
    Stub.Module = S == Shape::OtherDLL ? "app.dll" : "VCRUNTIME140.dll";
    Stub.IATAddr = 0x5000;
    auto &Code = Img.Segments.emplace_back();
    Code.VA = 0x4500;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Code.Data.resize(12);
    Code.Size = Code.FileSz = Code.Data.size();
    Img.ImportStubIndices.emplace(Code.VA, 0);
    ASSERT_NE(Img.findImportStubAt(Code.VA), nullptr);
    std::vector<MedFunc> Funcs(2);
    MedFunc &Handler = Funcs.back();
    Handler.Entry = 0x2000;
    auto &Info = Handler.ExceptionMetadata.emplace();
    Info.CodeRange = {Handler.Entry, Handler.Entry + 0x30};
    Info.Encoding = ExceptionEncoding::ARM64Unpacked;
    if (S == Shape::Incomplete)
      Info.ParseStatus = ExceptionParseStatus::Partial;
    auto &Call = Handler.CallInfos.emplace_back();
    Call.TargetAddr = Code.VA;
    Call.IsIndirect = S == Shape::Indirect;
    if (S == Shape::OrdinaryCall)
      Funcs.front().Blocks.emplace_back().Ops.push_back(
          op(NdOp::CALL, none(), {MedVar::makeConst(Handler.Entry, 8)}));
    auto &Ops = Handler.Blocks.emplace_back().Ops;
    MedVar X = reg(25, S == Shape::Volatile ? a64reg::X8 : a64reg::X25, 0);
    X.TheArch = Img.Arch;
    Ops.push_back(op(NdOp::COPY, X, {X}));
    if (S == Shape::PreservedOnly)
      Ops.push_back(op(NdOp::STORE, none(), {temp(20), X}));
    else
      Ops.push_back(op(NdOp::LOAD, temp(20), {X}));
    med_calling_conv_detail::exposeARMHandlerInputs(Img, Funcs);
    if (S != Shape::Inherited) {
      EXPECT_TRUE(Handler.Params.empty());
      continue;
    }
    ASSERT_EQ(Handler.Params.size(), 1u);
    ASSERT_EQ(Handler.TypedParams.size(), 1u);
    EXPECT_EQ(Handler.Params[0].RegOff, a64reg::X25);
    EXPECT_EQ(Handler.TypedParams[0].Name, "parent_X25");
  }
}

/// `push rbx; mov rbx, rcx; …; pop rbx; ret` in MedIR: the prologue saves the
/// caller's rbx below the entry stack pointer, the epilogue restores it.
MedFunc pushedRbx(CallingConv Convention = CallingConv::SysV_AMD64) {
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.CC = Convention;
  Func.FrameSize = 8;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
               op(NdOp::COPY, rbx(0), {rbx(0)}),
               op(NdOp::COPY, rcx(0), {rcx(0)}),
               op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(8, 8)}),
               op(NdOp::STORE, none(), {sp(1), rbx(0)}),
               op(NdOp::COPY, rbx(1), {rcx(0)}),
               op(NdOp::LOAD, temp(10), {sp(1)}),
               op(NdOp::COPY, rbx(2), {temp(10)}),
               op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(8, 8)}),
               op(NdOp::RETURN, none(), {rbx(1)})};
  Func.Blocks.push_back(std::move(Block));
  return Func;
}

class MedPrologueSaves : public ::testing::TestWithParam<bool> {
protected:
  void markStackAccesses(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                         StackEntryKind Entry = StackEntryKind::Call) {
    if (GetParam()) {
      markSourceStackAccesses(Func, Architecture, Format, Entry);
    } else {
      markCalleeSavePrologueSaves(Func, Architecture, Format, Entry);
      markReturnAddressReads(Func, Architecture, Format, Entry);
    }
  }
};

INSTANTIATE_TEST_SUITE_P(SourceStackAccesses, MedPrologueSaves,
                         ::testing::Bool(),
                         [](const ::testing::TestParamInfo<bool> &Info) {
                           return Info.param ? "Combined" : "Separate";
                         });

const MedOp &save(const MedFunc &Func) { return Func.Blocks[0].Ops[4]; }

TEST_P(MedPrologueSaves, AlignedSaveMustBePrivateForEveryEntryResidue) {
  for (int Case : {0, 1, 2}) {
    SCOPED_TRACE(Case);
    auto Func = pushedRbx();
    Func.FrameSize = 48;
    auto &Ops = Func.Blocks[0].Ops;
    const auto Mask =
        MedVar::makeConst(uint64_t(-32), 8, ConstantAddressProvenance::Scalar);
    Ops[3] = op(NdOp::INT_AND, sp(1), {sp(0), Mask});
    Ops.insert(Ops.begin() + 4,
               op(NdOp::INT_SUB, temp(11), {sp(1), MedVar::makeConst(8, 8)}));
    Ops[5].Inputs[0] = temp(11);
    Ops[7].Inputs[0] = temp(11);
    Ops[9] = op(NdOp::COPY, sp(2), {sp(0)});
    if (Case == 1) {
      // The save is at -16 or -32. A store at -32 aliases only one layout.
      Ops.insert(Ops.begin() + 7, op(NdOp::INT_SUB, temp(12),
                                     {sp(0), MedVar::makeConst(32, 8)}));
      Ops.insert(Ops.begin() + 8, op(NdOp::STORE, none(), {temp(12), rcx(0)}));
    }
    if (Case == 2)
      Ops.back().Inputs[0] = temp(10);
    markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(Ops[5].PrologueSave, Case == 0);
  }
}

TEST_P(MedPrologueSaves, ARecoveredCallArgumentObservesTheSavedWord) {
  for (bool Forward : {false, true}) {
    auto Func = pushedRbx();
    auto &Ops = Func.Blocks.front().Ops;
    Ops.back() = op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 8)});
    Ops.back().IsTailCall = true;
    auto &Call = Func.CallInfos.emplace_back();
    Call.BlockId = 0;
    Call.OpIdx = Ops.size() - 1;
    Call.Args = {Forward ? temp(10) : rbx(1)};
    markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(save(Func).PrologueSave, !Forward);
  }
}

TEST_P(MedPrologueSaves, ACallCanObserveAnExposedSaveSlot) {
  for (bool InMetadata : {false, true}) {
    for (bool PassSlot : {false, true}) {
      SCOPED_TRACE(InMetadata);
      SCOPED_TRACE(PassSlot);
      auto Func = pushedRbx(CallingConv::Win64);
      Func.FrameSize = 40;
      auto &Ops = Func.Blocks.front().Ops;
      // Give the call its own home space. The save lies just above it.
      auto Call = op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 8)});
      const MedVar Argument = PassSlot ? temp(20) : rcx(0);
      if (InMetadata) {
        MedCallInfo Info;
        Info.BlockId = 0;
        Info.OpIdx = 7;
        Info.Args = {Argument};
        Func.CallInfos.push_back(Info);
      } else {
        Call.addInput(Argument);
      }
      Ops[8].Output = sp(4);
      Ops[8].Inputs[0] = sp(3);
      Ops[6].Inputs[0] = sp(3);
      Ops.insert(Ops.begin() + 5,
                 {op(NdOp::COPY, temp(20), {sp(1)}),
                  op(NdOp::INT_SUB, sp(2), {sp(1), MedVar::makeConst(32, 8)}),
                  Call,
                  op(NdOp::INT_ADD, sp(3), {sp(2), MedVar::makeConst(32, 8)})});
      markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
      EXPECT_EQ(save(Func).PrologueSave, !PassSlot);
    }
  }
}

TEST_P(MedPrologueSaves, AComputedFrameReadCanObserveTheSave) {
  auto Func = pushedRbx();
  auto &Ops = Func.Blocks.front().Ops;
  Ops.insert(Ops.begin() + 5, {op(NdOp::INT_ADD, temp(20), {sp(1), rcx(0)}),
                               op(NdOp::LOAD, temp(21), {temp(20)})});
  Ops.back().Inputs[0] = temp(21);
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(save(Func).PrologueSave);
}

TEST_P(MedPrologueSaves, AnotherFrameObjectsAddressLeavesTheSave) {
  // A frame address reaches the object it points into. Handing a callee the
  // buffer below the save, or reading that buffer at a run-time index, names
  // no byte of the save, as a va_list over homed arguments does not. An
  // index between the save's own address and the constant that reaches the
  // buffer, as `-O0` code indexes a local array through rbp, names the
  // buffer; so does the buffer's address plus an index biased low and a
  // constant that alone would reach the save.
  enum Shape { Passed, Indexed, IndexedThenOffset, IndexedTowardTheSave };
  for (bool InMetadata : {false, true}) {
    for (Shape Address :
         {Passed, Indexed, IndexedThenOffset, IndexedTowardTheSave}) {
      SCOPED_TRACE(InMetadata);
      SCOPED_TRACE(Address);
      auto Func = pushedRbx(CallingConv::Win64);
      Func.FrameSize = 40;
      auto &Ops = Func.Blocks.front().Ops;
      auto Call = op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 8)});
      if (InMetadata) {
        MedCallInfo Info;
        Info.BlockId = 0;
        Info.OpIdx = 9;
        Info.Args = {temp(22)};
        Func.CallInfos.push_back(Info);
      } else {
        Call.addInput(temp(22));
      }
      const MedOp Index = Address == Passed ? op(NdOp::COPY, temp(20), {sp(2)})
                          : Address == IndexedThenOffset
                              ? op(NdOp::INT_ADD, temp(20), {sp(1), rcx(0)})
                              : op(NdOp::INT_ADD, temp(20), {sp(2), rcx(0)});
      const MedOp Offset =
          Address == IndexedThenOffset
              ? op(NdOp::INT_ADD, temp(22),
                   {temp(20), MedVar::makeConst(uint64_t(-32), 8)})
          : Address == IndexedTowardTheSave
              ? op(NdOp::INT_ADD, temp(22),
                   {temp(20), MedVar::makeConst(32, 8)})
              : op(NdOp::COPY, temp(22), {temp(20)});
      const MedOp Read = Address == Passed
                             ? op(NdOp::COPY, temp(21), {rcx(0)})
                             : op(NdOp::LOAD, temp(21), {temp(22)});
      Ops[8].Output = sp(4);
      Ops[8].Inputs[0] = sp(3);
      Ops[6].Inputs[0] = sp(3);
      Ops.insert(Ops.begin() + 5,
                 {op(NdOp::INT_SUB, sp(2), {sp(1), MedVar::makeConst(32, 8)}),
                  Index, Offset, Read, Call,
                  op(NdOp::INT_ADD, sp(3), {sp(2), MedVar::makeConst(32, 8)})});
      markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
      EXPECT_TRUE(save(Func).PrologueSave);
    }
  }
}

TEST_P(MedPrologueSaves, DataReadThroughAFrameAddressIsNoEscape) {
  // An SSE operation with a memory operand reads the frame through its
  // address, and what it returns is data: a call that receives the result
  // reaches no frame slot.
  auto Func = pushedRbx(CallingConv::Win64);
  Func.FrameSize = 40;
  auto &Ops = Func.Blocks.front().Ops;
  Ops[8].Output = sp(4);
  Ops[8].Inputs[0] = sp(3);
  Ops[6].Inputs[0] = sp(3);
  Ops.insert(Ops.begin() + 5,
             {op(NdOp::INT_SUB, sp(2), {sp(1), MedVar::makeConst(32, 8)}),
              op(NdOp::INTRINSIC, temp(21), {sp(2)}),
              op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 8), temp(21)}),
              op(NdOp::INT_ADD, sp(3), {sp(2), MedVar::makeConst(32, 8)})});
  markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
  EXPECT_TRUE(save(Func).PrologueSave);
}

TEST_P(MedPrologueSaves, APushedEntryValueIsAPrologueSave) {
  MedFunc Func = pushedRbx();
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_TRUE(save(Func).PrologueSave);
  // Marking keeps every operation where call records find it.
  EXPECT_EQ(Func.Blocks[0].Ops.size(), 10u);
}

TEST(MedSourceStackAccesses, APrivateCallConsumesEveryRecordedWord) {
  enum Change {
    Match,
    MissingWord,
    WrongSlot,
    DifferentValue,
    DifferentTarget,
    MissingStore,
    RepeatedStore,
    RepeatedOrigin,
    EqualValues,
    SameDestination,
    OtherRegister,
    ShiftSP,
    UnknownWord,
    RegisterArgument,
    Reserved,
    MovedWord,
    Restored,
    SameRestore,
    MissingValue,
    MissingRestore,
    AmbiguousRestore,
    AmbiguousValue,
    DeadValue,
    DeadRestore,
    NewStack,
    ConflictingStack,
    StaleAddress,
    CallBetween,
    ExtraStore,
    AnotherCall,
    ShortAddress,
    AtomicStore,
    SegmentStore,
    LaterStore,
    ObservedStore,
    ShortStore,
    WrongSequence,
    WrongCall,
    DeadCall,
    Native,
    Count
  };
  for (int I = Match; I != Count; ++I) {
    const auto Edit = static_cast<Change>(I);
    SCOPED_TRACE(I);
    MedFunc F;
    F.Entry = 0x1000;
    F.CC = CallingConv::CDECL;
    F.FrameSize = 96;
    F.AnalysisOnly = Edit != Native;
    auto &EH = F.ExceptionMetadata.emplace();
    EH.CodeRange = {F.Entry, 0x1080};
    EH.ParseStatus = ExceptionParseStatus::Complete;
    EH.Encoding = ExceptionEncoding::X86ScopeTableEH3;
    EH.Personality = ExceptionPersonality::ExceptHandler3;
    EH.Registration.emplace();
    auto &Facts = F.RegistrationStates.emplace().Display.emplace();
    Facts.FrameFromEntry = -4;
    Facts.StackFromEntry = -80;
    Facts.PrivateStackCalls[{0x1020, 0}] = {0x1800, {{0x101b, 1}, {0x101a, 1}}};

    const auto Format = MedVar::makeConst(0x2000, 4);
    const auto Value = MedVar::makeConst(17, 4);
    const auto Target = MedVar::makeConst(0x1800, 4);
    const bool Inherited = Edit >= Restored && Edit <= CallBetween;
    auto &Block = F.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = F.Entry;
    Block.EndAddr = 0x1025;
    auto &Ops = Block.Ops;
    const auto SP = [](int Version) {
      auto V = sp(Version);
      V.TheArch = Arch::X86;
      V.Size = 4;
      return V;
    };
    const auto Four = MedVar::makeConst(4, 4);
    Ops = {op(NdOp::INT_SUB, SP(1), {SP(0), Four}),
           op(NdOp::STORE, none(), {SP(1), Value}),
           op(NdOp::INT_SUB, SP(2), {SP(1), Four}),
           op(NdOp::STORE, none(), {SP(2), Format}),
           op(NdOp::CALL, none(), {Target})};
    auto Base = temp(6);
    Base.TheArch = Arch::X86;
    Base.Size = 4;
    if (Edit == Reserved || Edit == MovedWord || Inherited) {
      auto At = temp(4);
      At.TheArch = Arch::X86;
      At.Size = 4;
      auto Start = Inherited ? Base : SP(0);
      if (Edit == StaleAddress)
        ++Start.SSAVer;
      Ops[0] = op(NdOp::INT_ADD, At,
                  {Start, Edit == MovedWord ? MedVar::makeConst(8, 4) : Four});
      Ops[1].Inputs[0] = At;
      Ops[2] = op(NdOp::INT_ZEXT, temp(5), {Start});
      Ops[3].Inputs[0] = Ops[2].Output;
    }
    Ops[0].Addr = Ops[1].Addr = 0x101a;
    Ops[2].Addr = Ops[3].Addr = 0x101b;
    Ops[0].OriginSeq = Ops[2].OriginSeq = 0;
    Ops[1].OriginSeq = Ops[3].OriginSeq = 1;
    Ops[4].Addr = 0x1020;
    Ops[4].OriginSeq = 0;

    auto &Call = F.CallInfos.emplace_back();
    Call.BlockId = 0;
    Call.OpIdx = 4;
    Call.IntegerRegisterArgCount = Call.FloatingRegisterArgCount = 0;
    Call.VarArgFixedCount = 1;
    Call.TargetAddr = Target.ConstVal;
    Call.Args = {Format, Value};
    Call.StackArgumentSlotBytes = 4;
    Call.StackArgumentOffsets = {0, 4};
    if (Edit == MissingWord)
      Call.Args.pop_back();
    if (Edit == WrongSlot)
      Call.StackArgumentOffsets.back() = 8;
    if (Edit == DifferentValue)
      ++Call.Args.back().ConstVal;
    if (Edit == DifferentTarget)
      ++Call.TargetAddr;
    if (Edit == MissingStore)
      Ops[1].Dead = true;
    if (Edit == RepeatedStore)
      Ops.push_back(Ops[3]);
    if (Edit == RepeatedOrigin || Edit == EqualValues) {
      Ops[1].Inputs[1] = Call.Args.back() = Format;
      if (Edit == RepeatedOrigin) {
        auto &Stores = Facts.PrivateStackCalls.begin()->second.Stores;
        Stores.back() = Stores.front();
      }
    }
    if (Edit == SameDestination)
      Ops[1].Inputs[0] = SP(2);
    if (Edit == OtherRegister)
      Ops[1].Inputs[0].RegOff = x86reg::RAX;
    if (Edit == ShiftSP)
      Ops[2].Inputs[1].ConstVal = 8;
    if (Edit == UnknownWord)
      Ops[1].Inputs[1] = Call.Args.back() =
          MedVar::makeUnspecified(4, Arch::X86);
    if (Edit == RegisterArgument)
      Call.IntegerRegisterArgCount = 1;
    if (Edit == ShortAddress)
      Ops[1].Inputs[0].Size = 2;
    if (Edit == ExtraStore || Edit == AnotherCall) {
      auto More = Edit == ExtraStore ? Ops[1] : Ops[4];
      More.Addr = 0x101c;
      Ops.insert(Ops.begin() + 4, More);
      ++Call.OpIdx;
    }
    if (Edit == AtomicStore)
      Ops[1].MemoryOrdering = NdMemoryOrdering::Release;
    if (Edit == SegmentStore)
      Ops[1].MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    if (Edit == LaterStore) {
      std::swap(Ops[1], Ops[4]);
      Call.OpIdx = 1;
    }
    if (Edit == ObservedStore)
      Ops[1].SourceObserved = true;
    if (Edit == ShortStore)
      Ops[1].Inputs[1].Size = 2;
    if (Edit == WrongSequence)
      ++Ops[3].OriginSeq;
    if (Edit == WrongCall)
      ++Call.OpIdx;
    if (Edit == DeadCall)
      Ops[4].Dead = true;
    // A handler can restore ESP in a predecessor. The addresses in
    // the call block then use the temporary that ESP was copied from.
    if (Inherited) {
      MedBlock Restore;
      Restore.Id = 1;
      Restore.StartAddr = F.Entry;
      Restore.EndAddr = Block.StartAddr = 0x101a;
      Restore.Succs = {Block.Id};
      Block.Preds = {Restore.Id};
      auto Frame = reg(7, x86reg::RBP, 0);
      Frame.TheArch = Arch::X86;
      Frame.Size = 4;
      Restore.Ops = {op(NdOp::INT_SUB, Base, {Frame, MedVar::makeConst(76, 4)}),
                     op(NdOp::COPY, SP(1), {Base})};
      if (Edit == MissingValue)
        Restore.Ops.erase(Restore.Ops.begin());
      if (Edit == MissingRestore)
        Restore.Ops.pop_back();
      if (Edit == AmbiguousRestore)
        Restore.Ops.push_back(op(NdOp::COPY, SP(1), {Frame}));
      if (Edit == DeadRestore)
        Restore.Ops.back().Dead = true;
      if (Edit == DeadValue)
        Restore.Ops.front().Dead = true;
      if (Edit == AmbiguousValue)
        Restore.Ops.push_back(op(NdOp::COPY, Base, {Frame}));
      if (Edit == NewStack)
        Restore.Ops.push_back(op(NdOp::INT_SUB, SP(2), {SP(1), Four}));
      if (Edit == CallBetween) {
        Ops.insert(Ops.begin(), op(NdOp::CALL, none(), {Target}));
        ++Call.OpIdx;
      }
      if (Edit == ConflictingStack || Edit == SameRestore) {
        MedBlock Other;
        Other.EndAddr = Block.StartAddr;
        Other.Succs = {Block.Id};
        Other.Id = 2;
        Other.StartAddr = Restore.EndAddr = 0x1018;
        Other.Preds = {Restore.Id};
        Restore.Succs.push_back(Other.Id);
        if (Edit == ConflictingStack)
          Other.Ops = {op(NdOp::INT_SUB, SP(2), {SP(1), Four})};
        Block.Preds.push_back(Other.Id);
        F.Blocks.insert(F.Blocks.begin(), std::move(Other));
      }
      F.Blocks.insert(F.Blocks.begin(), std::move(Restore));
    }

    markKeptRegisterSpills(F, Arch::X86, BinaryFormat::COFF);
    const bool Omit = Edit == Match || Edit == EqualValues ||
                      Edit == Reserved || Edit == Restored ||
                      Edit == SameRestore;
    for (const auto &Op : F.Blocks.back().Ops)
      EXPECT_EQ(Op.PrologueSave, Op.Opcode == NdOp::STORE && Omit);
  }
}

TEST(MedSourceStackAccesses, EH3SavesNeedAnUnobservedCompletePushGroup) {
  enum class Use {
    Private,
    Native,
    Realigned,
    MissingStack,
    DifferentStack,
    HandlerRead,
    BodyRead,
    PartialWrite,
    AddressTaken,
    MissingOrigin,
    WrongRegister,
    NonPush,
    ProtectedSlot,
    FutureValue,
    NonAdjacent,
    Argument,
    OtherPersonality
  };
  for (Use Case :
       {Use::Private, Use::Native, Use::Realigned, Use::MissingStack,
        Use::DifferentStack, Use::HandlerRead, Use::BodyRead, Use::PartialWrite,
        Use::AddressTaken, Use::MissingOrigin, Use::WrongRegister, Use::NonPush,
        Use::ProtectedSlot, Use::FutureValue, Use::NonAdjacent, Use::Argument,
        Use::OtherPersonality}) {
    SCOPED_TRACE(static_cast<unsigned>(Case));
    MedFunc F;
    F.Entry = 0x1000;
    F.CC = CallingConv::CDECL;
    F.FrameSize = 64;
    F.AnalysisOnly = Case != Use::Native;
    auto &EH = F.ExceptionMetadata.emplace();
    EH.CodeRange = {F.Entry, 0x1080};
    EH.ParseStatus = ExceptionParseStatus::Complete;
    EH.Encoding = ExceptionEncoding::X86ScopeTableEH3;
    EH.Personality = ExceptionPersonality::ExceptHandler3;
    EH.Registration.emplace();
    auto &Facts = F.RegistrationStates.emplace().Display.emplace();
    Facts.FrameFromEntry = -4;
    Facts.StackFromEntry = -44;
    Facts.RecordFromFrame = -16;
    Facts.FrameAddressesTaken.insert(-28);
    if (Case == Use::Realigned)
      EH.Registration->RealignedFrame.emplace();
    if (Case == Use::MissingStack)
      Facts.StackFromEntry.reset();
    if (Case == Use::DifferentStack)
      Facts.StackFromEntry = -48;
    if (Case == Use::HandlerRead)
      Facts.FrameReads[-36] = {0x1060};
    if (Case == Use::AddressTaken)
      Facts.FrameAddressesTaken.insert(-38);
    if (Case == Use::OtherPersonality)
      EH.Personality = ExceptionPersonality::ExceptHandler4;
    const auto SI = reg(4, x86reg::RSI, 0);
    const auto DI = reg(5, x86reg::RDI, 0);
    auto &Block = F.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = F.Entry;
    const auto Word = MedVar::makeConst(4, 4);
    auto &Ops = Block.Ops;
    Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
           op(NdOp::COPY, rbx(0), {rbx(0)}),
           op(NdOp::COPY, SI, {SI}),
           op(NdOp::COPY, DI, {DI}),
           op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(32, 4)}),
           op(NdOp::INT_SUB, sp(2), {sp(1), Word}),
           op(NdOp::STORE, none(), {sp(2), rbx(0)}),
           op(NdOp::INT_SUB, sp(3), {sp(2), Word}),
           op(NdOp::STORE, none(), {sp(3), SI}),
           op(NdOp::INT_SUB, sp(4), {sp(3), Word}),
           op(NdOp::STORE, none(), {sp(4), DI})};
    for (unsigned I = 0; I < 3; ++I) {
      Ops[5 + 2 * I].Addr = Ops[6 + 2 * I].Addr = 0x1010 + I;
      Ops[6 + 2 * I].OriginSeq = 1;
    }
    if (Case == Use::MissingOrigin)
      Ops[8].OriginSeq = -1;
    if (Case == Use::WrongRegister)
      Ops[8].Inputs[1] = DI;
    if (Case == Use::NonPush)
      ++Ops[7].Addr;
    if (Case == Use::NonAdjacent)
      Ops[9].Addr = Ops[10].Addr = 0x1014;
    if (Case == Use::FutureValue)
      Ops[6].Inputs[1] = rbx(2);
    if (Case == Use::ProtectedSlot)
      Facts.RecordFromFrame = -32;
    if (Case == Use::PartialWrite)
      Ops.push_back(op(NdOp::STORE, none(), {sp(3), Word}));
    if (Case == Use::BodyRead)
      Ops.push_back(op(NdOp::LOAD, temp(9), {sp(2)}));
    Ops.push_back(
        op(NdOp::RETURN, none(), {Case == Use::BodyRead ? temp(9) : Word}));
    for (auto &Op : Ops) {
      Op.Output.TheArch = Arch::X86;
      if (Op.Output.Size)
        Op.Output.Size = 4;
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        Op.Inputs[I].TheArch = Arch::X86;
        Op.Inputs[I].Size = 4;
      }
    }
    if (Case == Use::PartialWrite)
      Ops[11].Inputs[1].Size = 1;
    if (Case == Use::Argument)
      F.CallInfos.emplace_back().Args.push_back(Ops[6].Inputs[0]);
    markKeptRegisterSpills(F, Arch::X86, BinaryFormat::COFF);
    for (unsigned I : {6, 8, 10})
      EXPECT_EQ(Ops[I].PrologueSave, Case == Use::Private) << I;
  }
}

TEST(MedSourceStackAccesses, Win32ReusesThePushSlotOutsideItsSaveLifetime) {
  enum class Use {
    Before,
    After,
    During,
    Read,
    Escaped,
    Reentry,
    Handler,
    Partial,
    Argument,
    Unpaired,
    Separate,
    Joined,
    CallAfterPush,
    NotPush
  };
  for (Use Case :
       {Use::Before, Use::After, Use::During, Use::Read, Use::Escaped,
        Use::Reentry, Use::Handler, Use::Partial, Use::Argument, Use::Unpaired,
        Use::Separate, Use::Joined, Use::CallAfterPush, Use::NotPush}) {
    SCOPED_TRACE(static_cast<int>(Case));
    auto F = pushedRbx(CallingConv::CDECL);
    F.FrameSize = 4;
    F.Blocks.resize(2);
    auto &First = F.Blocks.front(), &Second = F.Blocks.back();
    Second.Id = 1;
    Second.StartAddr = F.Entry + 0x10;
    First.Succs = {1};
    Second.Preds = {0};
    auto &A = First.Ops, &B = Second.Ops;
    auto Return = A.back();
    A.pop_back();
    A[3].Inputs[1].ConstVal = A[8].Inputs[1].ConstVal = 4;
    A[3].Addr = A[4].Addr = F.Entry + 1;
    A[6].Addr = A[7].Addr = A[8].Addr = F.Entry + 2;
    const auto Word = MedVar::makeConst(4, 4);
    const auto Literal = MedVar::makeConst(10, 4);
    const bool Prior = Case == Use::Before || Case == Use::CallAfterPush;
    if (Prior) {
      B.assign(A.begin() + 3, A.end());
      A.resize(3);
      A.push_back(op(NdOp::INT_SUB, sp(3), {sp(0), Word}));
      A.push_back(op(NdOp::STORE, none(), {sp(3), Literal}));
      A.push_back(op(NdOp::INT_ADD, sp(4), {sp(3), Word}));
      B.front().Inputs[0] = sp(4);
      if (Case == Use::CallAfterPush)
        B.insert(B.begin() + 2,
                 op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 4)}));
    } else {
      B = {op(NdOp::INT_SUB, sp(3), {sp(2), Word}),
           op(NdOp::STORE, none(), {sp(3), Literal}),
           op(NdOp::INT_ADD, sp(4), {sp(3), Word})};
      if (Case == Use::NotPush)
        A[4].Addr++;
      if (Case == Use::Separate || Case == Use::Joined) {
        if (Case == Use::Separate) {
          A.push_back(Return);
          First.Succs.clear();
          Second.Preds.clear();
          B.front().Inputs[0] = sp(0);
        }
        B.insert(B.begin() + 2, op(NdOp::LOAD, temp(20), {sp(3)}));
        Return.Inputs[0] = temp(20);
      }
      if (Case == Use::During)
        A.insert(A.begin() + 6, op(NdOp::STORE, none(), {sp(1), Literal}));
      if (Case == Use::Read)
        Return.Inputs[0] = rbx(2);
      if (Case == Use::Escaped)
        A.push_back(
            op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 4), sp(1)}));
      if (Case == Use::Reentry) {
        Second.Succs = {0};
        First.Preds = {1};
      }
      if (Case == Use::Handler)
        F.RegistrationStates.emplace();
      if (Case == Use::Unpaired)
        A[7].Output = rcx(1);
    }
    B.push_back(Return);
    for (auto &Block : F.Blocks)
      for (MedOp &Op : Block.Ops) {
        Op.Output.TheArch = Arch::X86;
        if (Op.Output.Size)
          Op.Output.Size = 4;
        for (unsigned K = 0; K < Op.NumInputs; ++K) {
          Op.Inputs[K].TheArch = Arch::X86;
          Op.Inputs[K].Size = 4;
        }
      }
    if (Case == Use::Argument)
      F.CallInfos.emplace_back().Args.push_back(A[4].Inputs[1]);
    if (Case == Use::Partial)
      B[1].Inputs[1].Size = 1;
    markCalleeSavePrologueSaves(F, Arch::X86, BinaryFormat::COFF);
    EXPECT_EQ((Prior ? B[1] : A[4]).PrologueSave, Case == Use::Before ||
                                                      Case == Use::After ||
                                                      Case == Use::Separate);
    EXPECT_FALSE((Prior ? A[4] : B[1]).PrologueSave);
  }
}

TEST(MedSourceStackAccesses, Win32PairedCpuQueriesNeedTwoDeadRestores) {
  enum class Use {
    Private,
    Result,
    Intervening,
    LaterRead,
    Overwrite,
    Call,
    Partial,
    Handler,
    Opaque,
    MissingOutput,
    Escape
  };
  for (Use Case : {Use::Private, Use::Result, Use::Intervening, Use::LaterRead,
                   Use::Overwrite, Use::Call, Use::Partial, Use::Handler,
                   Use::Opaque, Use::MissingOutput, Use::Escape}) {
    SCOPED_TRACE(static_cast<int>(Case));
    auto F = pushedRbx(CallingConv::CDECL);
    F.FrameSize = 4;
    F.Blocks.resize(2);
    F.Blocks.front().Ops.resize(3);
    F.Blocks.front().Succs = {1};
    auto &Body = F.Blocks.back();
    Body.Id = 1;
    Body.StartAddr = F.Entry + 0x10;
    Body.Preds = {0};
    auto &Ops = Body.Ops;
    auto X86 = [](MedVar V) {
      V.TheArch = Arch::X86;
      V.Size = 4;
      return V;
    };
    for (auto &Seed : F.Blocks.front().Ops) {
      Seed.Output = X86(Seed.Output);
      Seed.Inputs[0] = X86(Seed.Inputs[0]);
    }
    const auto Word = MedVar::makeConst(4, 4);
    const auto Leaf = MedVar::makeConst(0, 4);
    const auto Cpu = MedVar::makeConst(uint64_t(Intrinsic::Cpuid), 2);
    const auto PushQueryPop = [&](int I, MedVar Saved) {
      const auto Top = X86(sp(2 * I + 1));
      const auto Result = X86(temp(10 + I));
      const auto PC = Body.StartAddr + 8 * I;
      Ops.push_back(op(NdOp::INT_SUB, Top, {X86(sp(2 * I)), Word}));
      Ops.back().Addr = PC;
      Ops.push_back(op(NdOp::STORE, none(), {Top, Saved}));
      Ops.back().Addr = PC;
      auto Query = op(NdOp::INTRINSIC, X86(temp(20 + I)), {Cpu, Leaf, Leaf});
      Query.Addr = PC + 1;
      for (unsigned J = 0; J < intrinsicOutputCount(Intrinsic::Cpuid); ++J)
        Query.IntrinsicOutputs.push_back(X86(temp(30 + 10 * I + J)));
      Ops.push_back(Query);
      Ops.push_back(op(NdOp::LOAD, Result, {Top}));
      Ops.back().Addr = PC + 3;
      Ops.push_back(op(NdOp::COPY, X86(rbx(I + 1)), {Result}));
      Ops.back().Addr = PC + 3;
      Ops.push_back(op(NdOp::INT_ADD, X86(sp(2 * I + 2)), {Top, Word}));
      Ops.back().Addr = PC + 3;
      return Result;
    };
    const MedVar A = PushQueryPop(0, X86(rbx(0)));
    const MedVar B = PushQueryPop(1, A);
    MedVar Out = Leaf;
    if (Case == Use::Intervening)
      Out = A;
    if (Case == Use::Result)
      Out = B;
    if (Case == Use::Escape)
      Out = X86(sp(1));
    if (Case == Use::Handler)
      F.RegistrationStates.emplace();
    if (Case == Use::MissingOutput)
      Ops[2].IntrinsicOutputs.pop_back();
    if (Case == Use::Opaque)
      Ops[8].Inputs[0] = MedVar::makeConst(uint64_t(Intrinsic::Popf), 2);
    if (Case == Use::Call)
      Ops.push_back(op(NdOp::CALL, none(), {MedVar::makeConst(0x3410, 4)}));
    if (Case == Use::LaterRead || Case == Use::Overwrite ||
        Case == Use::Partial) {
      if (Case != Use::LaterRead)
        Ops.push_back(op(
            NdOp::STORE, none(),
            {X86(sp(3)), MedVar::makeConst(1, Case == Use::Partial ? 1 : 4)}));
      Out = X86(temp(15));
      Ops.push_back(op(NdOp::LOAD, Out, {X86(sp(3))}));
    }
    Ops.push_back(op(NdOp::RETURN, none(), {Out}));
    markCalleeSavePrologueSaves(F, Arch::X86, BinaryFormat::COFF);
    const bool Unobserved = Case == Use::Private || Case == Use::Overwrite;
    EXPECT_EQ(Ops[1].PrologueSave, Unobserved);
    EXPECT_EQ(Ops[7].PrologueSave, Unobserved);
    EXPECT_FALSE(Ops[2].PrologueSave);
    EXPECT_FALSE(Ops[8].PrologueSave);
  }
}

TEST(MedSourceStackAccesses, ChangedStoresLoseTheirOldPrologueProof) {
  MedFunc Func = pushedRbx();
  markSourceStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  ASSERT_TRUE(save(Func).PrologueSave);
  Func.Blocks[0].Ops[4].Inputs[1] =
      MedVar::makeConst(0, Func.Blocks[0].Ops[4].Inputs[1].Size);
  markSourceStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(save(Func).PrologueSave);
}

TEST_P(MedPrologueSaves, SaveAndReturnAddressAnnotationsShareTheFrame) {
  for (StackEntryKind Entry :
       {StackEntryKind::Call, StackEntryKind::ProcessEntry}) {
    SCOPED_TRACE(static_cast<int>(Entry));
    MedFunc Func = pushedRbx();
    auto &Ops = Func.Blocks[0].Ops;
    Ops.insert(Ops.end() - 1, op(NdOp::LOAD, temp(20), {sp(2)}));
    markStackAccesses(Func, Arch::X64, BinaryFormat::ELF, Entry);
    EXPECT_TRUE(save(Func).PrologueSave);
    EXPECT_EQ(Ops[9].ReturnAddressRead, Entry == StackEntryKind::Call);
    EXPECT_FALSE(Ops[6].ReturnAddressRead);
    EXPECT_EQ(Ops.size(), 11u);
  }
}

TEST_P(MedPrologueSaves, ARestoreTheBodyReadsKeepsItsSave) {
  MedFunc Func = pushedRbx();
  Func.Blocks[0].Ops.back() = op(NdOp::RETURN, none(), {rbx(2)});
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(save(Func).PrologueSave);
}

TEST(KeptRegisterSpills, LoopPushReusesOnlyAnOverwrittenCallSlot) {
  MedFunc F;
  F.Entry = 0x1000;
  F.FrameSize = 8;
  F.Blocks.resize(2);
  auto &Entry = F.Blocks[0];
  Entry.Id = 0;
  Entry.StartAddr = F.Entry;
  Entry.Succs = {1};
  Entry.Ops = {op(NdOp::COPY, sp(0), {sp(0)}), op(NdOp::COPY, rbx(0), {rbx(0)}),
               op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(8, 8)})};
  auto &Loop = F.Blocks[1];
  Loop.Id = 1;
  Loop.StartAddr = F.Entry + 0x10;
  Loop.Preds = {0, 1};
  Loop.Succs = {1};
  PhiNode Phi;
  Phi.Output = rbx(1);
  Phi.Args = {{0, rbx(0)}, {1, rbx(2)}};
  Loop.Phis.push_back(Phi);
  Loop.Ops = {op(NdOp::STORE, none(),
                 {sp(1), MedVar::makeConst(Loop.StartAddr + 5, 8)}),
              op(NdOp::CALL, none(), {MedVar::makeConst(0x2000, 8)}),
              op(NdOp::STORE, none(), {sp(1), rbx(1)}),
              op(NdOp::LOAD, rbx(2), {sp(1)})};
  Loop.Ops[0].Addr = Loop.Ops[1].Addr = Loop.StartAddr;
  Loop.Ops[2].Addr = Loop.StartAddr + 5;
  // Only a bound call can rule out a stack argument in the shared word.
  auto &Call = F.CallInfos.emplace_back();
  Call.BlockId = Loop.Id;
  Call.OpIdx = 1;
  auto Observed = F;
  auto &Ops = Observed.Blocks[1].Ops;
  Ops.insert(Ops.begin() + 2, op(NdOp::LOAD, temp(20), {sp(1)}));
  markKeptRegisterSpills(Observed, Arch::X64, BinaryFormat::ELF, nullptr);
  EXPECT_FALSE(Ops[3].PrologueSave);
  EXPECT_EQ(Ops[4].Opcode, NdOp::LOAD);
  markKeptRegisterSpills(F, Arch::X64, BinaryFormat::ELF, nullptr);
  EXPECT_FALSE(Loop.Ops[0].PrologueSave);
  EXPECT_TRUE(Loop.Ops[2].PrologueSave);
  EXPECT_EQ(Loop.Ops[3].Opcode, NdOp::COPY);
  EXPECT_EQ(Loop.Ops[3].Inputs[0], rbx(1));
}

TEST(KeptRegisterSpills, SeparateArm64SavesRequireTheSameUnobservedEntryValue) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto Arm = [](int Id, uint64_t Offset, int Version) {
    auto V = reg(Id, Offset, Version);
    V.TheArch = Arch::AArch64;
    return V;
  };
  const auto X = [&](int Version) { return Arm(2, a64reg::X27, Version); };
  const auto SP = Arm(1, a64reg::SP, 0), Slot = Arm(1, a64reg::SP, 1);
  // One path saves and restores x27 before the loop. The loop saves
  // the same register again, this time through a three-way PHI.
  MedFunc Original;
  Original.Entry = 0x1000;
  Original.FrameSize = 16;
  Original.Blocks.resize(3);
  auto &Entry = Original.Blocks[0];
  Entry.Id = 0;
  Entry.StartAddr = Original.Entry;
  Entry.Succs = {1, 2};
  Entry.Ops = {op(NdOp::COPY, SP, {SP}), op(NdOp::COPY, X(0), {X(0)}),
               op(NdOp::INT_SUB, Slot, {SP, MedVar::makeConst(16, 8)})};
  auto &Prefix = Original.Blocks[1];
  Prefix.Id = 1;
  Prefix.StartAddr = Original.Entry + 0x10;
  Prefix.Preds = {0};
  Prefix.Succs = {2};
  Prefix.Ops = {op(NdOp::STORE, none(), {Slot, X(0)}),
                op(NdOp::LOAD, X(1), {Slot})};
  auto &Loop = Original.Blocks[2];
  Loop.Id = 2;
  Loop.StartAddr = Original.Entry + 0x20;
  Loop.Preds = {0, 1, 2};
  Loop.Succs = {2};
  PhiNode Phi;
  Phi.Output = X(2);
  Phi.Args = {{0, X(0)}, {1, X(1)}, {2, X(3)}};
  Loop.Phis.push_back(Phi);
  Loop.Ops = {op(NdOp::STORE, none(), {Slot, X(2)}),
              op(NdOp::LOAD, X(3), {Slot})};
  const auto Mark = [&](MedFunc &Func) {
    markKeptRegisterSpills(Func, Image.Arch, BinaryFormat::ELF, &Image);
  };
  auto OtherRegister = Original;
  OtherRegister.Blocks[1].Ops[0].Inputs[1] = Arm(3, a64reg::X26, 0);
  Mark(OtherRegister);
  EXPECT_FALSE(OtherRegister.Blocks[2].Ops[0].PrologueSave);
  auto Observed = Original;
  Observed.Blocks[2].Ops.push_back(op(NdOp::STORE, none(), {X(3), X(3)}));
  Mark(Observed);
  EXPECT_FALSE(Observed.Blocks[1].Ops[0].PrologueSave);
  EXPECT_FALSE(Observed.Blocks[2].Ops[0].PrologueSave);
  Mark(Original);
  for (const MedBlock *Part : {&Prefix, &Loop}) {
    EXPECT_TRUE(Part->Ops[0].PrologueSave);
    EXPECT_EQ(Part->Ops[1].Opcode, NdOp::COPY);
    EXPECT_EQ(Part->Ops[1].Inputs[0], X(0));
  }
}

TEST_P(MedPrologueSaves, OnlyObservedRestoreJoinsKeepTheirSave) {
  for (bool Observed : {false, true}) {
    SCOPED_TRACE(Observed);
    MedFunc Func = pushedRbx();
    auto &Entry = Func.Blocks.front();
    Entry.Ops.pop_back();
    Entry.Succs = {1};
    MedBlock Join;
    Join.Id = 1;
    Join.Preds = {0};
    PhiNode Phi;
    Phi.Output = rbx(3);
    Phi.Args.push_back({0, rbx(2)});
    Join.Phis.push_back(Phi);
    Join.Ops = {op(NdOp::COPY, temp(20), {rbx(3)}),
                op(NdOp::RETURN, none(), {Observed ? temp(20) : rcx(0)})};
    Func.Blocks.push_back(std::move(Join));
    markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(Func.Blocks.front().Ops[4].PrologueSave, !Observed);
  }
}

TEST_P(MedPrologueSaves, OnlyUnobservedRestoredExtensionsKeepTheSave) {
  for (bool Observed : {false, true}) {
    SCOPED_TRACE(Observed);
    MedFunc Func = pushedRbx();
    auto &Ops = Func.Blocks.front().Ops;
    MedVar Wide = temp(20);
    Wide.Size *= 2;
    Ops.insert(Ops.end() - 1, op(NdOp::INT_ZEXT, Wide, {temp(10)}));
    if (Observed)
      Ops.back() = op(NdOp::RETURN, none(), {Wide});
    markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(save(Func).PrologueSave, !Observed);
  }
}

// AArch64 `ldp d11, d10, [sp, #N]` writes the Q registers too, and where the
// body wrote one of them whole the lifter takes the D view back out of the
// restored Q: a piece of the restored value, extended again.
TEST_P(MedPrologueSaves, OnlyUnobservedPiecesOfARestoreKeepTheSave) {
  for (bool Observed : {false, true}) {
    SCOPED_TRACE(Observed);
    MedFunc Func = pushedRbx();
    auto &Ops = Func.Blocks.front().Ops;
    MedVar Wide = temp(20);
    Wide.Size *= 2;
    const MedVar Piece = temp(21);
    MedVar Again = temp(22);
    Again.Size *= 2;
    Ops.insert(Ops.end() - 1, op(NdOp::INT_ZEXT, Wide, {temp(10)}));
    Ops.insert(Ops.end() - 1,
               op(NdOp::SUBBYTES, Piece, {Wide, MedVar::makeConst(0, 8)}));
    Ops.insert(Ops.end() - 1, op(NdOp::INT_ZEXT, Again, {Piece}));
    if (Observed)
      Ops.back() = op(NdOp::RETURN, none(), {Piece});
    markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(save(Func).PrologueSave, !Observed);
  }
}

/// pushedRbx() with a body read of the save's bytes after the save, at
/// \p Position in its entry block, whose value only a comparison takes.
MedFunc readsSavedRbx(size_t Position = 6) {
  MedFunc Func = pushedRbx();
  auto &Ops = Func.Blocks[0].Ops;
  Ops.insert(Ops.begin() + Position, {op(NdOp::LOAD, temp(30), {sp(1)}),
                                      op(NdOp::INT_EQUAL, temp(31),
                                         {temp(30), MedVar::makeConst(0, 8)})});
  return Func;
}

/// Whether \p Read takes the caller's rbx, which the save stored, itself.
bool takesSavedRbx(const MedOp &Read, const MedVar &Output) {
  return Read.Opcode == NdOp::COPY && Read.NumInputs == 1 &&
         Read.Inputs[0] == rbx(0) && Read.Output == Output;
}

TEST_P(MedPrologueSaves, AReadTheBodyConsumesTakesTheSavedValue) {
  // An optimizer may read a save area past an array's end, on a path that
  // never runs, and only compute with the value. The read, not the entry,
  // now holds the unknown incoming value; the restore stays an unused one.
  MedFunc Func = readsSavedRbx();
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  const auto &Ops = Func.Blocks[0].Ops;
  EXPECT_TRUE(save(Func).PrologueSave);
  EXPECT_TRUE(takesSavedRbx(Ops[6], temp(30)));
  EXPECT_EQ(Ops[8].Opcode, NdOp::LOAD);
  EXPECT_EQ(Ops.size(), 12u);
}

TEST_P(MedPrologueSaves, AReadInALaterBlockTakesTheSavedValue) {
  MedFunc Func = readsSavedRbx();
  auto &Entry = Func.Blocks.front();
  MedBlock Body;
  Body.Id = 1;
  Body.StartAddr = Func.Entry + 0x10;
  Body.Preds = {0};
  Body.Ops.assign(Entry.Ops.begin() + 6, Entry.Ops.end());
  Entry.Ops.resize(6);
  Entry.Ops.push_back(
      op(NdOp::BRANCH, none(), {MedVar::makeConst(Body.StartAddr, 8)}));
  Entry.Succs = {1};
  Func.Blocks.push_back(std::move(Body));
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_TRUE(save(Func).PrologueSave);
  EXPECT_TRUE(takesSavedRbx(Func.Blocks[1].Ops[0], temp(30)));
}

TEST_P(MedPrologueSaves, OnlyAnUnknownSavedValueIsForwarded) {
  // A parameter's value and the frame pointer's are no unknown machine state:
  // the stored copy keeps them, and a body read reads it. So does a read the
  // save does not precede, a function an exceptional edge enters in another
  // frame context, and a value that leaves the function as it is: later
  // analyses would take a returned copy of the incoming register for no
  // result at all.
  for (int Mode = 0; Mode < 5; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func = readsSavedRbx(Mode == 2 ? 4 : 6);
    auto &Ops = Func.Blocks[0].Ops;
    const size_t Save = Mode == 2 ? 6 : 4;
    const size_t Read = Mode == 2 ? 4 : 6;
    if (Mode == 0) {
      MedVar Param = rbx(0);
      Param.Kind = MedVar::Param;
      Func.Params.push_back(Param);
    } else if (Mode == 1) {
      for (MedOp &Op : Ops) {
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].Kind == MedVar::Reg &&
              Op.Inputs[I].RegOff == reg::RBX)
            Op.Inputs[I].RegOff = reg::RBP;
        if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == reg::RBX)
          Op.Output.RegOff = reg::RBP;
      }
    } else if (Mode == 3) {
      Func.Blocks[0].ExceptionalSuccs.resize(1);
    } else {
      Ops.back() = op(NdOp::RETURN, none(), {temp(30)});
    }
    markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
    EXPECT_FALSE(Ops[Save].PrologueSave);
    EXPECT_EQ(Ops[Read].Opcode, NdOp::LOAD);
  }
}

/// `vpush {d8, d9}; ...; vpop {d8, d9}` in ARM32 MedIR. The restore rebuilds
/// q4 from its d halves, a join the restore proof must follow; \p Observed
/// returns that q4.
MedFunc pushedD8D9(bool Observed) {
  auto Reg = [](int Id, uint64_t Offset, uint16_t Size, int Version) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = Arch::ARM;
    V.Id = Id;
    V.RegOff = Offset;
    V.Size = Size;
    V.SSAVer = Version;
    return V;
  };
  const auto SP = [&](int Version) { return Reg(1, armreg::SP, 4, Version); };
  const auto D8 = [&](int Version) { return Reg(2, armreg::D(8), 8, Version); };
  const auto D9 = [&](int Version) { return Reg(3, armreg::D(9), 8, Version); };
  MedVar Q4 = Reg(4, armreg::D(8), 16, 1);
  MedVar High = temp(40);
  High.TheArch = Arch::ARM;
  High.Size = 4;
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.CC = CallingConv::ARM_AAPCS;
  Func.FrameSize = 16;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.Ops = {
      op(NdOp::COPY, SP(0), {SP(0)}),
      op(NdOp::COPY, D8(0), {D8(0)}),
      op(NdOp::COPY, D9(0), {D9(0)}),
      op(NdOp::INT_SUB, SP(1), {SP(0), MedVar::makeConst(16, 4)}),
      op(NdOp::STORE, none(), {SP(1), D8(0)}),
      op(NdOp::INT_ADD, High, {SP(1), MedVar::makeConst(8, 4)}),
      op(NdOp::STORE, none(), {High, D9(0)}),
      op(NdOp::LOAD, D8(1), {SP(1)}),
      op(NdOp::LOAD, D9(1), {High}),
      op(NdOp::CONCAT, Q4, {D9(1), D8(1)}),
      op(NdOp::INT_ADD, SP(2), {SP(1), MedVar::makeConst(16, 4)}),
      op(NdOp::RETURN, none(), {Observed ? Q4 : MedVar::makeConst(0, 4)})};
  Func.Blocks.push_back(std::move(Block));
  return Func;
}

TEST_P(MedPrologueSaves, AnARM32VpopRebuildsQ4FromItsRestores) {
  for (bool Observed : {false, true}) {
    SCOPED_TRACE(Observed);
    MedFunc Func = pushedD8D9(Observed);
    markStackAccesses(Func, Arch::ARM, BinaryFormat::ELF);
    const auto &Ops = Func.Blocks[0].Ops;
    EXPECT_EQ(Ops[4].PrologueSave, !Observed);
    EXPECT_EQ(Ops[6].PrologueSave, !Observed);
    EXPECT_EQ(Ops[7].Opcode, NdOp::LOAD);
    EXPECT_EQ(Ops[8].Opcode, NdOp::LOAD);
  }
}

/// An ARM32 body that spills d17's incoming value, unknown machine state no
/// caller defines, to its private frame and reloads it into t20: what a VLD1
/// lane load leaves in the other half of a scratch register. A frame address
/// spilled to the pointer slot [sp+8] is reloaded and read through: it
/// addresses [sp+12] unless \p IntoSpill points it at the spilled bytes.
MedFunc spillsUnknownD17(bool IntoSpill = false) {
  auto Reg = [](int Id, uint64_t Offset, uint16_t Size, int Version) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = Arch::ARM;
    V.Id = Id;
    V.RegOff = Offset;
    V.Size = Size;
    V.SSAVer = Version;
    return V;
  };
  auto Temp = [](int Id, uint16_t Size) {
    MedVar V = temp(Id);
    V.TheArch = Arch::ARM;
    V.Size = Size;
    return V;
  };
  const auto SP = [&](int Version) { return Reg(1, armreg::SP, 4, Version); };
  const MedVar D17 = Reg(2, armreg::D(17), 8, 0);
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.CC = CallingConv::ARM_AAPCS;
  Func.FrameSize = 16;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.Ops = {op(NdOp::COPY, SP(0), {SP(0)}),
               op(NdOp::COPY, D17, {D17}),
               op(NdOp::INT_SUB, SP(1), {SP(0), MedVar::makeConst(16, 4)}),
               op(NdOp::STORE, none(), {SP(1), D17}),
               op(NdOp::INT_ADD, Temp(10, 4), {SP(1), MedVar::makeConst(8, 4)}),
               op(NdOp::INT_ADD, Temp(11, 4),
                  {SP(1), MedVar::makeConst(IntoSpill ? 0 : 12, 4)}),
               op(NdOp::STORE, none(), {Temp(10, 4), Temp(11, 4)}),
               op(NdOp::LOAD, Temp(20, 8), {SP(1)}),
               op(NdOp::LOAD, Temp(12, 4), {Temp(10, 4)}),
               op(NdOp::LOAD, Temp(30, 4), {Temp(12, 4)}),
               op(NdOp::INT_ADD, SP(2), {SP(1), MedVar::makeConst(16, 4)}),
               op(NdOp::RETURN, none(), {Temp(30, 4)})};
  Func.Blocks.push_back(std::move(Block));
  return Func;
}

TEST(SourceUnknownSpills, AnUnobservedSpillOfUnknownStateIsLeftOut) {
  // Both C routes would fail at the store of d17's unknown bits, which the
  // reload's unused value never shows; the read through the reloaded frame
  // address takes other bytes.
  MedFunc Func = spillsUnknownD17();
  markSourceStackAccesses(Func, Arch::ARM, BinaryFormat::ELF);
  const auto &Ops = Func.Blocks[0].Ops;
  EXPECT_TRUE(Ops[3].PrologueSave);
  EXPECT_FALSE(Ops[6].PrologueSave);
  EXPECT_EQ(Ops[7].Opcode, NdOp::LOAD);
  EXPECT_EQ(Ops.size(), 12u);
}

TEST(SourceUnknownSpills, AnyObservationKeepsTheSpill) {
  for (int Mode = 0; Mode < 5; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func = spillsUnknownD17(/*IntoSpill=*/Mode == 0);
    auto &Ops = Func.Blocks[0].Ops;
    if (Mode == 1) {
      // The reload's value is returned.
      Ops.back() = op(NdOp::RETURN, none(), {Ops[7].Output});
    } else if (Mode == 2) {
      // It decides a branch.
      MedBlock Exit;
      Exit.Id = 1;
      Exit.StartAddr = Func.Entry + 0x20;
      Exit.Preds = {0};
      Exit.Ops = {Ops.back()};
      Ops.back() = op(NdOp::COND_BR, none(),
                      {MedVar::makeConst(Exit.StartAddr, 4), Ops[7].Output});
      Func.Blocks[0].Succs = {1};
      Func.Blocks.push_back(std::move(Exit));
    } else if (Mode == 3) {
      // A store outside the frame might fault where a handler can read the
      // frame, and it hands the frame address on; so might the read of
      // memory no image maps.
      Ops.insert(Ops.begin() + 4,
                 op(NdOp::STORE, none(),
                    {MedVar::makeConst(0x4000, 4), Ops[2].Output}));
      MedVar Read = Ops[8].Output;
      Read.Id = 40;
      Ops.insert(Ops.end() - 1,
                 op(NdOp::LOAD, Read, {MedVar::makeConst(0x4004, 4)}));
    } else if (Mode == 4) {
      // A call may read the frame.
      Ops.insert(Ops.end() - 1,
                 op(NdOp::CALL, none(), {MedVar::makeConst(0x2000, 4)}));
    }
    markSourceStackAccesses(Func, Arch::ARM, BinaryFormat::ELF);
    EXPECT_FALSE(Func.Blocks[0].Ops[3].PrologueSave);
  }
}

TEST(SourceUnknownSpills, ASpillOfAKnownValueIsUnchanged) {
  // Only a store that C could not write is left out by this proof.
  MedFunc Func = spillsUnknownD17();
  auto &Store = Func.Blocks[0].Ops[3];
  Store.Inputs[1] = MedVar::makeConst(0x1234, 8);
  markSourceStackAccesses(Func, Arch::ARM, BinaryFormat::ELF);
  EXPECT_FALSE(Store.PrologueSave);
}

TEST(SourceUnknownSpills, InputReadBeforeInitializingAPrivateWord) {
  enum Case {
    Plain,
    NoHandler,
    Handler,
    Incomplete,
    NotAnArgument,
    Narrow,
    FrameInput,
    Ordered,
    Segment,
    Partial,
    EarlyCall,
    ReadsSpill,
    Home
  };
  for (Arch A : {Arch::X86, Arch::X64})
    for (auto C :
         {Plain, NoHandler, Handler, Incomplete, NotAnArgument, Narrow,
          FrameInput, Ordered, Segment, Partial, EarlyCall, ReadsSpill, Home}) {
      if (A == Arch::X86 && C == Home)
        continue;
      SCOPED_TRACE(testing::Message() << getArchName(A) << ':' << C);
      const auto Size = getTargetRegInfo(A).PointerSize;
      const auto Word = [&](MedVar V) {
        V.TheArch = A;
        V.Size = Size;
        return V;
      };
      const auto SP = Word(sp(0)), Slot = Word(sp(1));
      const auto Scratch = Word(reg(4, x86reg::RAX, 0));
      auto Input = Word(rcx(0));
      if (A == Arch::X86) {
        Input.Kind = MedVar::Param;
        Input.Id = 0;
        Input.RegOff = kNoParamReg;
      }
      MedFunc F;
      F.Entry = 0x1000;
      F.FrameSize = 48;
      if (C != NotAnArgument)
        F.Params = {Input};
      if (C == Narrow)
        F.Params[0].Size = Size / 2;
      if (C == NoHandler || C == Handler || C == Incomplete) {
        ExceptionFunction EH;
        EH.Personality = C == Handler ? ExceptionPersonality::CSpecificHandler
                                      : ExceptionPersonality::None;
        EH.ParseStatus = C == Incomplete ? ExceptionParseStatus::Partial
                                         : ExceptionParseStatus::Complete;
        F.ExceptionMetadata = EH;
      }
      auto &B = F.Blocks.emplace_back();
      B.Id = 0;
      B.StartAddr = F.Entry;
      B.Ops = {op(NdOp::COPY, SP, {SP}), op(NdOp::COPY, Scratch, {Scratch})};
      if (A == Arch::X64)
        B.Ops.push_back(op(NdOp::COPY, Input, {Input}));
      B.Ops.push_back(op(C == Home ? NdOp::INT_ADD : NdOp::INT_SUB, Slot,
                         {SP, MedVar::makeConst(Size, Size)}));
      const auto Spill = B.Ops.size();
      B.Ops.push_back(op(NdOp::STORE, none(), {Slot, Scratch}));
      const auto Addr = Word(temp(10));
      B.Ops.push_back(
          op(NdOp::INT_ADD, Addr,
             {C == FrameInput ? Slot : Input,
              MedVar::makeConst(C == FrameInput ? 0 : Size, Size)}));
      if (A == Arch::X86)
        B.Ops.push_back(op(NdOp::INT_ZEXT, temp(11), {Addr}));
      const auto Load = B.Ops.size();
      auto Value = Word(temp(12));
      if (C == Partial)
        Value.Size /= 2;
      auto Read = op(NdOp::LOAD, Value, {A == Arch::X86 ? temp(11) : Addr});
      if (C == Ordered)
        Read.MemoryOrdering = NdMemoryOrdering::Acquire;
      if (C == Segment)
        Read.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
      B.Ops.push_back(Read);
      auto Call =
          op(NdOp::CALL, none(), {MedVar::makeConst(0x2000, Size), Slot});
      if (C == EarlyCall)
        B.Ops.push_back(Call);
      if (C == ReadsSpill)
        B.Ops.push_back(op(NdOp::LOAD, Word(temp(14)), {Slot}));
      B.Ops.push_back(op(NdOp::STORE, none(), {Slot, Value}));
      B.Ops.push_back(Call);
      B.Ops.push_back(op(NdOp::LOAD, Word(temp(13)), {Slot}));
      B.Ops.push_back(
          op(NdOp::RETURN, none(), {Word(temp(C == ReadsSpill ? 14 : 13))}));
      std::set<const MedOp *> Overwritten;
      markSourceStackAccesses(F, A, BinaryFormat::COFF, StackEntryKind::Call,
                              nullptr, &Overwritten);
      EXPECT_EQ(B.Ops[Spill].PrologueSave, C == Plain || C == NoHandler);
      EXPECT_EQ(B.Ops[Load].Opcode, NdOp::LOAD);
      EXPECT_FALSE(B.Ops[Load].Dead);
      EXPECT_FALSE(Overwritten.count(&B.Ops[Spill]));
    }
}

TEST_P(MedPrologueSaves, RestoredRegisterViewsAreNotValueObservers) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (unsigned Observer = 0; Observer != 4; ++Observer) {
      SCOPED_TRACE(testing::Message()
                   << unsigned(Architecture) << ':' << Observer);
      const auto &TRI = getTargetRegInfo(Architecture);
      const uint16_t Width = TRI.PointerSize;
      MedFunc Func = pushedRbx();
      Func.FrameSize = Width;
      auto &Ops = Func.Blocks.front().Ops;
      // AArch64 LDP D8 also writes a zero-extended Q8, whose later D view
      // can be synchronized again. Neither view observes the saved bits
      // unless an ordinary operation actually consumes it.
      const auto Adapt = [&](MedVar &Value) {
        Value.TheArch = Architecture;
        Value.Size = Width;
        if (Value.Kind == MedVar::Reg) {
          if (Value.Id == kSP)
            Value.RegOff = TRI.StackPointer;
          else if (Value.Id == kRBX)
            Value.RegOff = Architecture == Arch::AArch64
                               ? TRI.VecRegBase + 8 * TRI.VecRegStride
                               : TRI.CalleeSaveRegs.front();
          else if (Value.Id == kRCX)
            Value.RegOff = TRI.IntParamRegs.front();
        }
      };
      for (MedOp &Operation : Ops) {
        Adapt(Operation.Output);
        for (unsigned I = 0; I < Operation.NumInputs; ++I)
          Adapt(Operation.Inputs[I]);
      }
      Ops[3].Inputs[1].ConstVal = Width;
      Ops[8].Inputs[1].ConstVal = Width;
      auto Wide = temp(20);
      Wide.TheArch = Architecture;
      Wide.Size = 2 * Width;
      auto Narrow = temp(21);
      Narrow.TheArch = Architecture;
      Narrow.Size = Width;
      auto WideAgain = Wide;
      WideAgain.Id = 22;
      Ops.insert(Ops.end() - 1,
                 {op(NdOp::INT_ZEXT, Wide, {Ops[6].Output}),
                  op(NdOp::SUBBYTES, Narrow, {Wide, MedVar::makeConst(0, 4)}),
                  op(NdOp::INT_ZEXT, WideAgain, {Narrow})});
      if (Observer == 1)
        Ops.back().Inputs[0] = Narrow;
      else if (Observer == 2)
        Ops.back().Inputs[0] = WideAgain;
      else if (Observer == 3)
        Ops.insert(
            Ops.end() - 1,
            op(NdOp::CALL, none(), {MedVar::makeConst(0x2000, Width), Narrow}));
      markStackAccesses(Func, Architecture, BinaryFormat::ELF);
      EXPECT_EQ(save(Func).PrologueSave, Observer == 0);
    }
}

TEST_P(MedPrologueSaves, AComputedValueIsNoSave) {
  MedFunc Func = pushedRbx();
  Func.Blocks[0].Ops[4] = op(NdOp::STORE, none(), {sp(1), rbx(1)});
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(save(Func).PrologueSave);
}

TEST_P(MedPrologueSaves, AnOverwritePreventsOnlyTheCalleeSaveProof) {
  MedFunc Func = pushedRbx();
  auto &Ops = Func.Blocks[0].Ops;
  Ops.insert(Ops.begin() + 6, op(NdOp::STORE, none(), {sp(1), rcx(0)}));
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  // It no longer restores rbx's entry value. The combined source pass can
  // nevertheless discard that value: its bytes are overwritten before use.
  EXPECT_EQ(save(Func).PrologueSave, GetParam());
  EXPECT_EQ(Ops.size(), 11u);
}

TEST_P(MedPrologueSaves, AReadBeforeTheOverwriteKeepsTheSave) {
  MedFunc Func = pushedRbx();
  auto &Ops = Func.Blocks[0].Ops;
  Ops.insert(Ops.begin() + 6, op(NdOp::LOAD, temp(20), {sp(1)}));
  Ops.insert(Ops.begin() + 7, op(NdOp::STORE, none(), {sp(1), rcx(0)}));
  Ops.back() = op(NdOp::RETURN, none(), {temp(20)});
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(save(Func).PrologueSave);
  EXPECT_EQ(Ops.size(), 12u);
}

TEST_P(MedPrologueSaves, OverwritesKillOnlyTheirOwnEntrySpillBytes) {
  for (uint16_t Bytes : {4, 8}) {
    SCOPED_TRACE(Bytes);
    MedFunc Func = pushedRbx();
    auto &Ops = Func.Blocks[0].Ops;
    MedVar Value = rcx(0);
    Value.Size = Bytes;
    Ops.insert(Ops.begin() + 6, op(NdOp::STORE, none(), {sp(1), Value}));
    markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
    // Reusing a save slot defeats the register-save recognizer. Combined
    // source preparation can still prove the initial bytes unobservable
    // when a complete overwrite precedes every load; a partial one cannot.
    EXPECT_EQ(save(Func).PrologueSave, GetParam() && Bytes == 8);
    EXPECT_FALSE(Ops[6].PrologueSave);
  }
}

TEST(SourceStackSpills, OverwrittenValuesNeedNotComeFromTheEntry) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (MedVar::VarKind Kind :
           {MedVar::Reg, MedVar::Temp, MedVar::Unspecified}) {
        SCOPED_TRACE(testing::Message() << unsigned(Architecture) << ':'
                                        << unsigned(Format) << ':' << Kind);
        const auto &TRI = getTargetRegInfo(Architecture);
        const auto Width = TRI.PointerSize;
        auto SP = reg(1, TRI.StackPointer, 0);
        SP.TheArch = Architecture;
        SP.Size = Width;
        auto Address = temp(10);
        Address.TheArch = Architecture;
        Address.Size = Width;
        auto Value = MedVar::makeUnspecified(Width, Architecture);
        if (Kind != MedVar::Unspecified) {
          Value = reg(2, TRI.IntReturnReg, 3);
          Value.Kind = Kind;
          Value.TheArch = Architecture;
          Value.Size = Width;
        }
        MedFunc Func;
        Func.Entry = 0x1000;
        Func.FrameSize = Width;
        MedBlock Block;
        Block.Id = 0;
        Block.StartAddr = Func.Entry;
        Block.Ops = {
            op(NdOp::COPY, SP, {SP}),
            op(NdOp::INT_SUB, Address, {SP, MedVar::makeConst(Width, Width)}),
            op(NdOp::STORE, none(), {Address, Value}),
            op(NdOp::STORE, none(), {Address, MedVar::makeConst(19, Width)}),
            op(NdOp::RETURN, none(), {MedVar::makeConst(19, Width)})};
        Func.Blocks.push_back(std::move(Block));
        markSourceStackAccesses(Func, Architecture, Format);
        EXPECT_TRUE(Func.Blocks[0].Ops[2].PrologueSave);
        EXPECT_EQ(Func.Blocks[0].Ops.size(), 5u);
      }
}

TEST(SourceStackSpills, OnlyCompleteImageReadsCanCrossACompleteOverwrite) {
  for (unsigned Mode = 0; Mode < 11; ++Mode) {
    SCOPED_TRACE(Mode);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits64;
    Segment Storage;
    Storage.VA = 0x2000;
    Storage.Size = Storage.FileSz = 8;
    Storage.Data.resize(8);
    Storage.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Image.Segments.push_back(std::move(Storage));
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.FrameSize = 40;
    const auto Home = temp(10);
    auto ImageAddress = MedVar::makeConst(
        Mode == 1 ? 0x2001 : 0x2000, 8,
        Mode == 2   ? ConstantAddressProvenance::Unknown
        : Mode == 3 ? ConstantAddressProvenance::AddressFragment
        : Mode == 4 ? ConstantAddressProvenance::CodeAddress
                    : ConstantAddressProvenance::Address);
    if (Mode == 5)
      ImageAddress = rcx(0);
    if (Mode == 10)
      ImageAddress.AddressOwnerVA = 0x3000;
    auto Read = op(NdOp::LOAD, temp(11), {ImageAddress});
    if (Mode == 6)
      Read.MemoryOrdering = NdMemoryOrdering::Acquire;
    if (Mode == 7)
      Read.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
    if (Mode == 8)
      Read = op(NdOp::STORE, none(), {ImageAddress, Home});
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    Block.Ops = {
        op(NdOp::COPY, sp(0), {sp(0)}), op(NdOp::COPY, rcx(0), {rcx(0)}),
        op(NdOp::INT_ADD, Home, {sp(0), MedVar::makeConst(8, 8)}),
        op(NdOp::STORE, none(), {Home, rcx(0)}), Read,
        op(NdOp::STORE, none(),
           {Home, MedVar::makeConst(19, Mode == 9 ? 4 : 8)}),
        // Once all original bytes are overwritten, a later opaque borrow
        // may inspect them without making the discarded incoming value live.
        op(NdOp::CALL, temp(12), {MedVar::makeConst(0x3000, 8), Home}),
        op(NdOp::RETURN, none(), {temp(11)})};
    Func.Blocks.push_back(std::move(Block));
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF,
                            StackEntryKind::Call, &Image);
    EXPECT_EQ(Func.Blocks.front().Ops[3].PrologueSave, Mode == 0);
    EXPECT_EQ(Func.Blocks.front().Ops[4].Opcode, Read.Opcode);
    EXPECT_EQ(Func.Blocks.front().Ops[4].MemoryOrdering, Read.MemoryOrdering);
    EXPECT_EQ(Func.Blocks.front().Ops.size(), 8U);
  }
}

TEST(SourceStackSpills, DiscardedSpillInputsStillNeedImplicitCallProofs) {
  for (unsigned Mode = 0; Mode < 13; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.FrameSize = 40;
    Func.Params = {rcx(0)};
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    const auto Home = temp(10);
    Block.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
                 op(NdOp::COPY, rcx(0), {rcx(0)}),
                 op(NdOp::INT_ADD, Home, {sp(0), MedVar::makeConst(8, 8)}),
                 op(NdOp::STORE, none(), {Home, rcx(0)}),
                 op(NdOp::STORE, none(), {Home, MedVar::makeConst(0, 8)})};
    if (Mode == 3)
      Block.Ops.push_back(op(NdOp::COPY, reg(4, x86reg::RDX, 1), {rcx(0)}));
    if (Mode == 7)
      Block.Ops.push_back(op(NdOp::COPY, temp(11), {rcx(0)}));
    if (Mode != 2 && Mode < 8) {
      auto Overwrite = rcx(1);
      Overwrite.Size = Mode == 1 ? 1 : 8;
      Block.Ops.push_back(
          op(NdOp::COPY, Overwrite,
             {Mode == 7 ? temp(11) : MedVar::makeConst(42, Overwrite.Size)}));
    }
    auto Call = op(NdOp::CALL, temp(12), {MedVar::makeConst(0x3000, 8)});
    Call.Addr = 0x1010;
    Call.OriginSeq = 7;
    Call.CallSiteId = 1;
    if (Mode >= 8) {
      auto &Proof = Func.CallUnreadRegisters[1];
      Proof.Instruction = Call.Addr;
      Proof.OriginSeq = Call.OriginSeq;
      Proof.Target = Mode == 9 ? 0x4000 : 0x3000;
      Proof.Families = GPRFamilyMask{1} << (x86reg::RCX / 8);
    }
    if (Mode == 4) {
      MedCallInfo Info;
      Info.BlockId = 0;
      Info.OpIdx = Block.Ops.size();
      Info.TargetAddr = 0x3000;
      Info.Args = {rcx(0)};
      Func.CallInfos.push_back(Info);
    }
    if (Mode == 5)
      Block.ExceptionalSuccs.resize(1);
    if (Mode >= 10) {
      Func.ExceptionMetadata.emplace();
      Func.ExceptionMetadata->ParseStatus =
          Mode == 12 ? ExceptionParseStatus::Partial
                     : ExceptionParseStatus::Complete;
      Func.ExceptionMetadata->Personality = Mode == 11
                                                ? ExceptionPersonality::Unknown
                                                : ExceptionPersonality::None;
    }
    Block.Ops.push_back(Call);
    Block.Ops.push_back(op(NdOp::RETURN, none(),
                           {Mode == 6 ? rcx(0) : MedVar::makeConst(0, 8)}));
    Func.Blocks.push_back(std::move(Block));
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(unobservedSourceSpillParameters(Func),
              Mode == 0 || Mode == 8 || Mode == 10 ? std::set<unsigned>{0}
                                                   : std::set<unsigned>{});
  }
}

TEST(SourceStackSpills, RegisterSuffixesNeedCurrentSourceCalleeProofs) {
  for (unsigned Mode = 0; Mode < 13; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params = {rcx(0)};
    MedVar Low = reg(4, x86reg::RCX, 0);
    Low.Size = 1;
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    Block.Ops = {op(NdOp::COPY, rcx(0), {rcx(0)}), op(NdOp::COPY, Low, {Low})};
    auto Call = op(NdOp::CALL, temp(10),
                   {MedVar::makeConst(Mode == 2 ? 0x4000 : 0x3000, 8), rcx(0)});
    Call.Addr = 0x1010;
    Call.OriginSeq = 7;
    Call.CallSiteId = 1;
    MedCallInfo Info;
    Info.BlockId = 0;
    Info.OpIdx = Block.Ops.size();
    Info.TargetAddr = 0x3000;
    Info.Args = {rcx(0)};
    Info.IsIndirect = Mode == 3;
    if (Mode != 9)
      Func.CallInfos.push_back(Info);
    Block.Ops.push_back(Call);
    if (Mode == 5)
      Block.Ops.push_back(op(NdOp::COPY, reg(5, x86reg::RDX, 1), {rcx(0)}));
    if (Mode == 6) {
      auto High = temp(11);
      High.Size = 1;
      Block.Ops.push_back(
          op(NdOp::SUBBYTES, High, {rcx(0), MedVar::makeConst(1, 1)}));
      Block.Ops.push_back(op(NdOp::RETURN, none(), {High}));
    } else {
      Block.Ops.push_back(op(NdOp::RETURN, none(), {Mode == 4 ? rcx(0) : Low}));
    }
    if (Mode == 7)
      Block.ExceptionalSuccs.resize(1);
    if (Mode == 8)
      Func.SourceParametersBound = true;
    if (Mode == 12)
      Func.ModuleAnalysisRoots = {Func.Entry, 0x1010};
    Func.Blocks.push_back(std::move(Block));
    SourceCalleeParameterReads Callees;
    if (Mode != 1)
      Callees[0x3000][0] = Mode == 10 ? 4 : 0;
    size_t Budget = Mode == 11 ? 1 : 4096;
    const auto Reads = sourceRegisterParameterReads(Func, Callees, Budget);
    const SourceRegisterParameterReads Expected =
        Mode == 0 || Mode == 9 ? SourceRegisterParameterReads{{0, 1}}
        : Mode == 10           ? SourceRegisterParameterReads{{0, 4}}
                               : SourceRegisterParameterReads{};
    EXPECT_EQ(Reads, Expected);
    const auto Index = valueReadsOf(Func);
    Budget = Mode == 11 ? 1 : 4096;
    EXPECT_EQ(
        sourceRegisterParameterReads(Func, Callees, Budget, {}, Index.get()),
        Expected);
  }
}

TEST(SourceStackSpills, NarrowParametersProveTheirOwnReadWidth) {
  for (uint16_t Bytes : {1, 2, 4}) {
    MedVar Low = reg(4, x86reg::RCX, 0);
    Low.Size = Bytes;
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params = {Low};
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    Block.Ops = {op(NdOp::COPY, rcx(0), {rcx(0)}), op(NdOp::COPY, Low, {Low}),
                 op(NdOp::RETURN, none(), {Low})};
    Func.Blocks.push_back(std::move(Block));
    auto reads = [&] {
      size_t Budget = 4096;
      return sourceRegisterParameterReads(Func, {}, Budget);
    };
    EXPECT_EQ(reads(), (SourceRegisterParameterReads{{0, Bytes}}));
    auto &Ops = Func.Blocks.front().Ops;
    Ops.back().Inputs[0] = rcx(0);
    EXPECT_TRUE(reads().empty());
    Ops.back().Inputs[0] = Low;
    Ops.insert(Ops.end() - 1,
               op(NdOp::INDIR_CALL, temp(10), {reg(5, x86reg::RDX, 0)}));
    EXPECT_TRUE(reads().empty());
    Ops.erase(Ops.end() - 2);
    Func.ExceptionMetadata.emplace();
    Func.ExceptionMetadata->ParseStatus = ExceptionParseStatus::Partial;
    EXPECT_TRUE(reads().empty());
  }
}

TEST(SourceStackSpills, GSInputDestructionKeepsExceptionalFrameObservers) {
  for (unsigned Case = 0; Case != 25; ++Case) {
    SCOPED_TRACE(Case);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params = {rcx(0)};
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    auto Call =
        op(NdOp::CALL, temp(20), {MedVar::makeConst(0x3000, 8), rcx(0)});
    Call.Addr = 0x1004;
    Call.OriginSeq = 0;
    Block.Ops = {op(NdOp::COPY, rcx(0), {rcx(0)}), Call,
                 op(NdOp::RETURN, none(), {temp(20)})};
    Func.Blocks.push_back(std::move(Block));
    ExceptionFunction EH;
    EH.CodeRange = {Func.Entry, 0x1020};
    EH.Encoding = Case == 1 ? ExceptionEncoding::X64UnwindV2
                            : ExceptionEncoding::X64UnwindV1;
    EH.UnwindVersion = Case == 1 ? 2 : 1;
    EH.UnwindFlags = 3;
    EH.Personality = ExceptionPersonality::GSHandlerCheck;
    EH.PersonalityVA = 0x4000;
    EH.HandlerDataVA = 0x5000;
    EH.GSCookie.emplace();
    auto &Cookie = *EH.GSCookie;
    Cookie.ParseStatus = ExceptionParseStatus::Complete;
    Cookie.CookieOffset = Case == 2 ? 24 : (Case == 21 ? 32 : 40);
    Cookie.Payload = {uint8_t(Cookie.CookieOffset), 0, 0, 0};
    if (Case == 3)
      Cookie.HasAlignment = true;
    if (Case == 4)
      EH.FrameRegister = 5;
    if (Case == 5)
      Cookie.Payload.pop_back();
    if (Case == 6)
      Cookie.Payload[0] ^= 8;
    if (Case == 7)
      EH.ParseStatus = ExceptionParseStatus::Partial;
    if (Case == 8)
      Cookie.ParseStatus = ExceptionParseStatus::Malformed;
    if (Case == 9)
      EH.Personality = ExceptionPersonality::GSHandlerCheckSEH;
    if (Case == 14)
      Cookie.HasUnwindHandler = true;
    if (Case == 15) {
      EH.DecodeProvenance.emplace();
      EH.DecodeProvenance->Structural.ParseStatus =
          ExceptionParseStatus::Partial;
    }
    if (Case == 18)
      Func.EntryKind = StackEntryKind::ProcessEntry;
    if (Case == 22) {
      UnwindOperation Machine;
      Machine.Kind = UnwindOperationKind::PushMachineFrame;
      EH.UnwindOperations.push_back(Machine);
    }
    if (Case == 23)
      EH.GSCookie.reset();
    if (Case == 24) {
      UnwindOperation Allocation;
      Allocation.Kind = UnwindOperationKind::AllocateSmall;
      EH.UnwindOperations.assign(64, Allocation);
    }
    Func.ExceptionMetadata = std::move(EH);
    const auto Low = [](va_t PC, NdOp Code, NdVar Output,
                        std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Addr = PC;
      Op.Opcode = Code;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      return Op;
    };
    LowBlock Original;
    Original.Id = 0;
    Original.StartAddr = Func.Entry;
    Original.EndAddr = 0x1010;
    const auto SP = NdVar::reg(x86reg::RSP, 8);
    const auto Input = NdVar::reg(x86reg::RCX, 8);
    Original.Ops = {
        Low(Func.Entry, NdOp::INT_SUB, SP, {SP, NdVar::cst(56, 8)}),
        Low(Case == 16 ? 0x2000 : Call.Addr, NdOp::CALL,
            NdVar::reg(x86reg::RAX, 8),
            {NdVar::cst(Case == 19 ? 0x3001 : 0x3000, 8)}),
        Low(0x1009, NdOp::INT_ADD, SP, {SP, NdVar::cst(56, 8)}),
        Low(0x100D, NdOp::RETURN, {}, {NdVar::reg(x86reg::RAX, 8)})};
    std::set<const MedOp *> Overwritten;
    if (Case == 11 || Case == 12) {
      // Even a transient store removed from MedIR may be the cookie's value
      // during an exception. A source-dead store cannot authorize this input.
      Original.Ops.insert(Original.Ops.begin() + 1,
                          Low(0x1002, NdOp::STORE, {}, {SP, Input}));
      if (Case == 12) {
        auto Save = op(NdOp::STORE, none(), {sp(0), rcx(0)});
        Save.Addr = 0x1002;
        Save.OriginSeq = 0;
        Save.PrologueSave = true;
        auto &Ops = Func.Blocks.front().Ops;
        Ops.insert(Ops.begin() + 1, Save);
        Overwritten.insert(&Ops[1]);
      }
    }
    if (Case == 13)
      Original.Ops.insert(
          Original.Ops.begin() + 1,
          Low(0x1002, NdOp::COPY, NdVar::reg(x86reg::RDX, 8), {Input}));
    SourceCalleeParameterOverwrites Callees;
    if (Case != 10 && Case != 20)
      Callees[0x3000].insert(0);
    size_t Budget = Case == 17 ? 1 : (Case == 24 ? 32 : 4096);
    EXPECT_EQ(sourceRegisterInputOverwrites(Func, {Original}, {}, Callees,
                                            Overwritten, Budget),
              Case == 0 || Case == 1 || Case == 21 ? std::set<unsigned>{0}
                                                   : std::set<unsigned>{});
    // The ordinary MedIR spill proof alone never grants this GS fact.
    Budget = 4096;
    EXPECT_TRUE(sourceRegisterParameterReads(Func, {{0x3000, {{0, 0}}}}, Budget)
                    .empty());
  }
}

TEST(SourceStackSpills,
     InputDestructionNeedsOriginalEntryAndCompleteOverwrites) {
  for (unsigned Mode = 0; Mode < 29; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.FrameSize = 40;
    Func.Params = {rcx(0)};
    const auto Home = temp(10);
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    Block.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
                 op(NdOp::COPY, rcx(0), {rcx(0)}),
                 op(NdOp::INT_ADD, Home, {sp(0), MedVar::makeConst(8, 8)}),
                 op(NdOp::STORE, none(), {Home, rcx(0)}),
                 op(NdOp::STORE, none(),
                    {Home, MedVar::makeConst(0, Mode == 6 ? 4 : 8)}),
                 op(NdOp::COPY, rcx(1), {MedVar::makeConst(42, 8)}),
                 op(NdOp::RETURN, none(), {MedVar::makeConst(0, 8)})};
    Block.Ops[3].Addr = 0x1004;
    Block.Ops[3].OriginSeq = 0;
    if (Mode == 20)
      Block.Ops[4].Dead = true;
    if (Mode == 21)
      Block.Ops[3].Dead = true;
    if (Mode == 3 || Mode == 22 || Mode == 23) {
      auto Hidden =
          Mode == 23 ? op(NdOp::CALL, temp(11), {MedVar::makeConst(0x3000, 8)})
                     : op(NdOp::LOAD, temp(11), {Home});
      Hidden.Dead = Mode >= 22;
      Block.Ops.insert(Block.Ops.begin() + 4, Hidden);
    }
    Func.Blocks.push_back(std::move(Block));
    if (Mode == 8)
      Func.ModuleAnalysisRoots = {Func.Entry, 0x1004};
    std::set<const MedOp *> Overwritten;
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF,
                            StackEntryKind::Call, nullptr, &Overwritten);
    const auto RCX = NdVar::reg(x86reg::RCX, 8);
    const auto Address = NdVar::tmp(Mode == 28 ? 10 : TmpBase, 8);
    auto Low = [&](va_t PC, NdOp Code, NdVar Out,
                   std::initializer_list<NdVar> Inputs) {
      LowOp O;
      O.Addr = PC;
      O.Opcode = Code;
      O.Output = Out;
      for (const auto &V : Inputs)
        O.addInput(V);
      return O;
    };
    std::vector<LowOp> Original = {
        Low(Func.Entry, NdOp::INT_ADD, Address,
            {NdVar::reg(x86reg::RSP, 8), NdVar::cst(8, 8)}),
        Low(0x1004, NdOp::STORE, {}, {Address, RCX}),
        Low(0x1008, NdOp::STORE, {}, {Address, NdVar::cst(0, 8)}),
        Low(0x100C, NdOp::COPY,
            NdVar::reg(x86reg::RCX, Mode == 1    ? 1
                                    : Mode == 13 ? 4
                                                 : 8),
            {NdVar::cst(42, 8)})};
    SourceCalleeParameterOverwrites Callees;
    if (Mode == 2 || Mode == 12)
      Original.insert(
          Original.begin() + 2,
          Low(0x1006, NdOp::COPY,
              Mode == 2 ? NdVar::reg(x86reg::RDX, 8) : NdVar::tmp(11, 8),
              {RCX}));
    if (Mode == 4)
      Original[1].Seq = 1;
    if (Mode == 7)
      Original.front().Addr += 1;
    if (Mode == 5 || Mode == 11) {
      auto Call = op(NdOp::CALL, temp(12), {MedVar::makeConst(0x3000, 8)});
      Call.Addr = 0x100A;
      Call.OriginSeq = 0;
      Func.Blocks.front().Ops.insert(Func.Blocks.front().Ops.end() - 1, Call);
      Original.back() = Low(0x100A, NdOp::CALL, {},
                            {NdVar::cst(Mode == 5 ? 0x4000 : 0x3000, 8)});
      Callees[0x3000].insert(0);
      // Vector insertion changes operation addresses: obtain current receipts.
      markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF,
                              StackEntryKind::Call, nullptr, &Overwritten);
    }
    if (Mode == 10)
      Original.insert(Original.begin() + 2,
                      Low(0x1006, NdOp::BRANCH, {}, {NdVar::cst(0x2000, 8)}));
    if ((Mode >= 14 && Mode < 20) || Mode == 28) {
      auto Read = Low(0x1006, NdOp::LOAD, NdVar::tmp(12, 8), {Address});
      auto Mask = Low(0x1006, NdOp::INT_AND, NdVar::tmp(13, 8),
                      {Read.Output, NdVar::scalar(Mode == 16 ? 1 : 0, 8)});
      Mask.Seq = 1;
      auto Save = Low(0x1006, NdOp::STORE, {}, {Address, Mask.Output});
      Save.Seq = 2;
      if (Mode == 15)
        Mask =
            Low(0x1006, NdOp::COPY, NdVar::reg(x86reg::RDX, 8), {Read.Output});
      if (Mode == 17)
        Read.MemoryOrdering = NdMemoryOrdering::Acquire;
      if (Mode == 18) {
        Mask = Low(0x1006, NdOp::COPY, NdVar::tmp(13, 8), {Read.Output});
        Save = Low(0x1006, NdOp::INT_AND, NdVar::tmp(13, 8),
                   {Mask.Output, NdVar::scalar(0, 8)});
      }
      if (Mode == 19) {
        Mask =
            Low(0x1006, NdOp::COPY, NdVar::tmp(12, 1), {NdVar::scalar(0, 1)});
        Save =
            Low(0x1006, NdOp::COPY, NdVar::reg(x86reg::RDX, 8), {Read.Output});
      }
      Original.insert(Original.begin() + 2, {Read, Mask, Save});
    }
    if (Mode >= 24 && Mode < 28) {
      auto Read = Low(0x1006, NdOp::LOAD, NdVar::tmp(32, 8), {Address});
      auto Reset =
          Low(0x1006, NdOp::COPY, NdVar::tmp(34, 2), {NdVar::scalar(0, 2)});
      Reset.Seq = 1;
      // The middle bytes were reset; either side still carries the load.
      auto Observe = Low(0x1006, NdOp::COPY, NdVar::reg(x86reg::RDX, 1),
                         {NdVar::tmp(Mode == 24   ? 33
                                     : Mode == 25 ? 36
                                                  : 34,
                                     1)});
      Observe.Seq = 2;
      if (Mode == 27) {
        Reset.Output = NdVar::tmp(48, 2);
        Reset.Inputs[0] = NdVar::tmp(33, 2);
        Observe.Inputs[0] = NdVar::tmp(49, 1);
      }
      Original.insert(Original.begin() + 2, {Read, Reset, Observe});
    }
    size_t Budget = Mode == 9 ? 1 : 4096;
    LowBlock OriginalBlock;
    OriginalBlock.Id = 0;
    OriginalBlock.StartAddr = Func.Entry;
    OriginalBlock.Ops = std::move(Original);
    const auto Killed = sourceRegisterInputOverwrites(
        Func, {OriginalBlock}, {{0, 0}}, Callees, Overwritten, Budget);
    EXPECT_EQ(Killed, Mode == 0 || Mode == 11 || Mode == 13 || Mode == 14 ||
                              Mode == 18 || Mode == 26
                          ? std::set<unsigned>{0}
                          : std::set<unsigned>{});
  }
}

TEST(SourceStackSpills, InputDestructionCoversEveryOriginalBranch) {
  for (unsigned Mode = 0; Mode < 25; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params = {rcx(0)};
    MedBlock Current;
    Current.Id = 0;
    Current.StartAddr = Func.Entry;
    Current.Ops = {op(NdOp::COPY, rcx(0), {rcx(0)}),
                   op(NdOp::RETURN, none(), {MedVar::makeConst(0, 8)})};
    const auto Low = [](va_t PC, NdOp Code, NdVar Out,
                        std::initializer_list<NdVar> Inputs) {
      LowOp O;
      O.Addr = PC;
      O.Opcode = Code;
      O.Output = Out;
      for (const auto &V : Inputs)
        O.addInput(V);
      return O;
    };
    const auto RCX = NdVar::reg(x86reg::RCX, 8);
    const auto RAX = NdVar::reg(x86reg::RAX, 8);
    std::vector<LowBlock> Original(4);
    for (size_t I = 0; I < Original.size(); ++I) {
      Original[I].Id = I;
      Original[I].StartAddr = Func.Entry + I * 0x10;
      Original[I].EndAddr = Original[I].StartAddr + 8;
    }
    Original[0].EndAddr = Original[1].StartAddr;
    Original[0].Succs = {1, 2};
    Original[0].Ops = {Low(0x1000, NdOp::COND_BR, {},
                           {NdVar::cst(0x1020, 8), NdVar::reg(x86reg::ZF, 1)})};
    for (size_t I : {1u, 2u}) {
      auto &Block = Original[I];
      Block.Preds = {0};
      Block.Succs = {3};
      Block.Ops = {
          Low(Block.StartAddr, NdOp::COPY,
              NdVar::reg(x86reg::RCX, I == 1 ? 8 : 4), {NdVar::cst(I, 8)}),
          Low(Block.StartAddr + 4, NdOp::BRANCH, {}, {NdVar::cst(0x1030, 8)})};
    }
    Original[3].Preds = {1, 2};
    Original[3].Ops = {Low(0x1030, NdOp::RETURN, {}, {RAX})};
    if (Mode == 1 || Mode == 7)
      Original[1].Ops.front() = Low(0x1010, NdOp::RETURN, {}, {RAX});
    if (Mode == 2)
      Original[1].Ops.front().Output.Size = 2;
    if (Mode == 3)
      Original[1].Ops.front() = Low(0x1010, NdOp::COPY, RAX, {RCX});
    if (Mode == 4) {
      Original[1].Ops = {
          Low(0x1010, NdOp::BRANCH, {}, {NdVar::cst(0x1010, 8)})};
      Original[1].Succs = {1};
      Original[1].Preds.push_back(1);
    }
    if (Mode == 5)
      Original[0].Ops.back().Inputs[0] = NdVar::cst(0x2000, 8);
    if (Mode == 6)
      Original[0].EndAddr = 0x1011;
    if (Mode == 7)
      Original[0].Ops.front().Opcode = NdOp::RETURN;
    if (Mode == 8)
      Original[1].Ops.front() = Low(0x1010, NdOp::LOAD, RAX, {RCX});
    if (Mode == 9)
      Original[0].Ops.front().Opcode = NdOp::INDIR_BR;
    if (Mode == 11)
      Original[1].ExceptionalSuccs.resize(1);
    if (Mode == 12)
      Original[0].Preds = {1};
    if (Mode == 13) {
      // Control flow after destruction cannot revive an earlier input that
      // left no copy in a register or live storage.
      Original[1].Ops.back().Inputs[0] = NdVar::cst(0x1010, 8);
      Original[1].Succs = {1};
      Original[1].Preds.push_back(1);
    }
    if (Mode == 14) {
      Original[1].Ops.front().Output = RAX;
      Original[2].Ops.front().Output = RAX;
      Original[3].Ops.insert(Original[3].Ops.begin(),
                             Low(0x1030, NdOp::COPY, RCX, {NdVar::cst(0, 8)}));
    }
    if (Mode == 15) {
      Original[0].Ops.front() =
          Low(0x1000, NdOp::COPY, RAX, {NdVar::cst(0, 8)});
      Original[0].Succs = {1};
    }
    if (Mode == 16)
      Original[0].Succs.push_back(3);
    SourceCalleeParameterOverwrites Callees;
    if ((Mode >= 17 && Mode <= 20) || Mode == 22) {
      const auto Call = Low(0x1010, NdOp::CALL, RAX, {NdVar::cst(0x3000, 8)});
      if (Mode == 19)
        Original[1].Ops.insert(Original[1].Ops.begin(), Call);
      else
        Original[1].Ops.front() = Call;
      auto Bound = op(NdOp::CALL, temp(10),
                      {MedVar::makeConst(Mode == 18 ? 0x4000 : 0x3000, 8)});
      Bound.Addr = 0x1010;
      Bound.OriginSeq = Mode == 22 ? 1 : 0;
      Bound.CallSiteId = 1;
      Current.Ops.insert(Current.Ops.begin() + 1, Bound);
      if (Mode == 19) {
        auto &Proof = Func.CallUnreadRegisters[1];
        Proof.Instruction = 0x1010;
        Proof.OriginSeq = 0;
        Proof.Target = 0x3000;
        Proof.Families = GPRFamilyMask{1} << (x86reg::RCX / 8);
      } else if (Mode != 20)
        Callees[0x3000].insert(0);
    }
    if (Mode == 21)
      Original[0].Ops.front().Inputs[1] = RCX;
    if (Mode == 23)
      Original[1].Ops.clear();
    if (Mode == 24)
      Original[2].StartAddr = Original[1].StartAddr;
    Func.Blocks.push_back(std::move(Current));
    size_t Budget = Mode == 10 ? 1 : 4096;
    const auto Killed = sourceRegisterInputOverwrites(Func, Original, {{0, 0}},
                                                      Callees, {}, Budget);
    EXPECT_EQ(Killed, Mode == 0 || Mode == 13 || Mode == 14 || Mode == 15 ||
                              Mode == 17 || Mode == 19
                          ? std::set<unsigned>{0}
                          : std::set<unsigned>{});
  }
}

TEST(SourceStackSpills, InputDestructionChecksPromotedStackReads) {
  for (unsigned Mode = 0; Mode < 13; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params.resize(5);
    Func.Params[0] = rcx(0);
    auto &Parameter = Func.Params[4];
    Parameter.Kind = MedVar::Param;
    Parameter.Id = 4;
    Parameter.Size = 8;
    Parameter.RegOff = kNoParamReg;
    MedBlock Current;
    Current.Id = 0;
    Current.StartAddr = Func.Entry;
    Current.Ops = {op(NdOp::COPY, rcx(0), {rcx(0)}),
                   op(NdOp::RETURN, none(), {MedVar::makeConst(0, 8)})};
    const auto Low = [](va_t PC, NdOp Code, NdVar Out,
                        std::initializer_list<NdVar> Inputs) {
      LowOp O;
      O.Addr = PC;
      O.Opcode = Code;
      O.Output = Out;
      for (const auto &V : Inputs)
        O.addInput(V);
      return O;
    };
    const auto SP = NdVar::reg(x86reg::RSP, 8);
    const auto FP = NdVar::reg(x86reg::RBP, 8);
    const auto RCX = NdVar::reg(x86reg::RCX, 8);
    const auto Address = NdVar::tmp(TmpBase, 8);
    const auto Value = NdVar::tmp(TmpBase + 8, 8);
    LowBlock Original;
    Original.Id = 0;
    Original.StartAddr = Func.Entry;
    Original.Ops = {
        Low(0x1000, NdOp::COPY, FP, {SP}),
        Low(0x1004, NdOp::INT_ADD, Address,
            {FP, NdVar::scalar(Mode == 1 ? 32 : 40, 8)}),
        Low(0x1004, NdOp::LOAD, Value, {Address}),
        Low(0x1004, NdOp::COPY, NdVar::reg(x86reg::RAX, 8), {Value}),
        Low(0x1008, NdOp::COPY, RCX, {NdVar::scalar(0, 8)}),
        Low(0x100C, NdOp::RETURN, {}, {})};
    Original.Ops[2].Seq = 1;
    Original.Ops[3].Seq = 2;
    if (Mode == 2)
      Original.Ops[0].Output.Size = 4;
    if (Mode == 3)
      Original.Ops[2].Output.Size = 16;
    if (Mode == 4)
      Parameter.Size = 4;
    if (Mode == 5)
      Parameter.Id = 5;
    if (Mode == 6) {
      Original.Ops.insert(
          Original.Ops.begin() + 1,
          Low(0x1002, NdOp::CALL, {}, {NdVar::scalar(0x2000, 8)}));
      auto Bound = op(NdOp::CALL, temp(10), {MedVar::makeConst(0x2000, 8)});
      Bound.Addr = 0x1002;
      Bound.OriginSeq = 0;
      Bound.CallSiteId = 1;
      Current.Ops.insert(Current.Ops.begin() + 1, Bound);
      auto &Proof = Func.CallUnreadRegisters[1];
      Proof.Instruction = Bound.Addr;
      Proof.OriginSeq = 0;
      Proof.Target = 0x2000;
      Proof.Families = GPRFamilyMask{1} << (x86reg::RCX / 8);
    }
    if (Mode == 7)
      Original.Ops[0].Inputs[0] = RCX;
    if (Mode == 9)
      Func.Params.resize(4);
    if (Mode == 10)
      Parameter.RegOff = x86reg::RAX;
    if (Mode == 11)
      Original.Ops[1].Opcode = NdOp::INT_OR;
    if (Mode == 12)
      Original.Ops.insert(Original.Ops.begin() + 3, Original.Ops[2]);
    Func.Blocks.push_back(std::move(Current));
    size_t Remaining = Mode == 8 ? 1 : 2048;
    const auto Killed = sourceRegisterInputOverwrites(
        Func, {Original}, {{0, 0}}, {}, {}, Remaining);
    EXPECT_EQ(Killed, Mode == 0 ? std::set<unsigned>{0} : std::set<unsigned>{});
  }
}

TEST(SourceStackSpills, StackParameterHolesKeepOriginalReadsAndEscapes) {
  for (unsigned Mode = 0; Mode < 29; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params.resize(7);
    for (unsigned P = 4; P < Func.Params.size(); ++P) {
      auto &Parameter = Func.Params[P];
      Parameter.Kind = MedVar::Param;
      Parameter.Id = P;
      Parameter.RegOff = kNoParamReg;
      Parameter.Size = 8;
      Parameter.TheArch = Arch::X64;
    }
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    auto Call = op(NdOp::CALL, temp(10), {MedVar::makeConst(0x3000, 8)});
    Call.Addr = 0x100C;
    Call.OriginSeq = 0;
    Call.CalleeRegisterArgs = Call.CalleeVectorArgs = Call.CalleeStackArgs = 0;
    Block.Ops = {Call, op(NdOp::RETURN, none(), {temp(10)})};
    Func.Blocks.push_back(std::move(Block));
    const auto SP = NdVar::reg(x86reg::RSP, 8);
    const auto RAX = NdVar::reg(x86reg::RAX, 8);
    const auto Address = NdVar::tmp(0x10000, 8);
    const auto Low = [](va_t PC, NdOp Opcode, NdVar Output,
                        std::initializer_list<NdVar> Inputs) {
      LowOp Result;
      Result.Addr = PC;
      Result.Opcode = Opcode;
      Result.Output = Output;
      for (const auto &V : Inputs)
        Result.addInput(V);
      return Result;
    };
    std::vector<LowOp> Original = {
        Low(0x1000, NdOp::INT_SUB, SP, {SP, NdVar::cst(40, 8)}),
        Low(0x1004, NdOp::INT_ADD, Address,
            {SP, NdVar::cst(Mode == 1   ? 80
                            : Mode == 2 ? 79
                                        : 88,
                            8)}),
        Low(0x1004, NdOp::LOAD, NdVar::reg(x86reg::RAX, Mode == 2 ? 2 : 8),
            {Address}),
        Low(0x1008, NdOp::INT_ADD, Address, {SP, NdVar::cst(96, 8)}),
        Low(0x1008, NdOp::LOAD, RAX, {Address}),
        Low(0x100C, NdOp::CALL, RAX, {NdVar::cst(0x3000, 8)}),
        Low(0x1010, NdOp::INT_ADD, SP, {SP, NdVar::cst(40, 8)}),
        Low(0x1014, NdOp::RETURN, {}, {RAX})};
    std::set<va_t> Declared{0x3000};
    if (Mode == 3)
      Func.Blocks[0].Ops[0].CalleeStackArgs = 15;
    if (Mode == 4)
      Declared.clear();
    if (Mode == 5)
      Func.Blocks[0].Ops[0].Inputs[0].ConstVal += 8;
    if (Mode == 6)
      Func.Blocks[0].Ops[0].OriginSeq = 1;
    if (Mode == 7)
      Original[1] = Low(0x1004, NdOp::COPY, NdVar::reg(x86reg::RCX, 8), {SP});
    if (Mode == 8)
      Original[2] = Low(0x1004, NdOp::STORE, {}, {Address, SP});
    if (Mode == 9)
      Original[1].Opcode = NdOp::INT_AND;
    if (Mode == 10)
      Original.insert(Original.begin() + 2,
                      Low(0x1004, NdOp::COPY, NdVar::tmp(Address.Offset, 1),
                          {NdVar::scalar(0, 1)}));
    if (Mode == 12) {
      Func.ExceptionMetadata.emplace();
      Func.ExceptionMetadata->Personality = ExceptionPersonality::Unknown;
    }
    if (Mode == 13)
      Func.Blocks.push_back(MedBlock{});
    if (Mode == 14)
      Original[2].MemoryOrdering = NdMemoryOrdering::Acquire;
    if (Mode == 15)
      Original[2].Opcode = NdOp::INTRINSIC;
    if (Mode == 16)
      Original[0].Addr += 1;
    if (Mode == 17)
      Original[6].Inputs[1].Offset += 8;
    if (Mode == 18)
      Func.Blocks[0].Ops[1].Inputs[0] = Func.Params[4];
    if (Mode == 19)
      Func.Blocks[0].Ops[0].IsTailCall = true;
    if (Mode == 20) {
      const auto Flag = NdVar::reg(x86reg::CF, 1);
      Original.insert(
          Original.begin() + 1,
          {Low(0x1002, NdOp::INT_EQUAL, Flag, {SP, NdVar::cst(0, 8)}),
           Low(0x1003, NdOp::COPY, NdVar::reg(x86reg::RCX, 1), {Flag})});
    }
    if (Mode == 21)
      Func.CC = CallingConv::SysV_AMD64;
    if (Mode == 22)
      Original[0].Inputs[0].Size = 4;
    if (Mode == 23) {
      Call.Addr += 4;
      Func.Blocks[0].Ops.insert(Func.Blocks[0].Ops.begin(), Call);
    }
    if (Mode == 24)
      Original[2].Inputs[0] = NdVar::reg(x86reg::RCX, 8);
    if (Mode == 25)
      Original[2].Addr += 1;
    if (Mode == 26 || Mode == 28) {
      const auto Flag = NdVar::reg(x86reg::CF, 1);
      Original.insert(
          Original.begin() + 6,
          Low(0x100D, NdOp::COPY, NdVar::reg(x86reg::RCX, 1), {Flag}));
      if (Mode == 28)
        Original.insert(Original.begin() + 6,
                        Low(0x100D, NdOp::COPY, Flag, {NdVar::scalar(0, 1)}));
      Original.insert(Original.begin() + 1, Low(0x1002, NdOp::INT_EQUAL, Flag,
                                                {SP, NdVar::cst(0, 8)}));
    }
    if (Mode == 27)
      Func.Blocks[0].Ops[0].CalleeStackArgs = 7;
    size_t Budget = Mode == 11 ? 1 : 4096;
    LowBlock OriginalBlock;
    OriginalBlock.Id = 0;
    OriginalBlock.StartAddr = Func.Entry;
    OriginalBlock.EndAddr = 0x1015;
    OriginalBlock.Ops = std::move(Original);
    EXPECT_EQ(unobservedSourceStackParameters(Func, {OriginalBlock}, Declared,
                                              Budget),
              Mode == 0 || Mode == 27 || Mode == 28 ? std::set<unsigned>{4}
              : Mode == 1 || Mode == 2              ? std::set<unsigned>{5}
                                                    : std::set<unsigned>{});
  }
}

TEST(SourceStackSpills, StackParametersTrackEntryBytesAcrossOverwrites) {
  enum Case {
    FullThenRead,
    PartialThenFullRead,
    PartialThenPartialRead,
    ReadThenWrite,
    UnknownReadBefore,
    UnknownReadAfter,
    CallBefore,
    CallAfter,
    SplitWrites,
    IncompleteSplit,
    AliasedWrite,
    OriginalParameterUse,
    ExhaustedWork,
    ExceptionalObserver,
    OrderedWrite,
    ForeignAddressSpace,
    TruncatedAddress,
    MissingEdge,
    DisconnectedCycle
  };
  for (unsigned Mode = FullThenRead; Mode <= DisconnectedCycle; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params.resize(5);
    auto &Parameter = Func.Params[4];
    Parameter.Kind = MedVar::Param;
    Parameter.Id = 4;
    Parameter.RegOff = kNoParamReg;
    Parameter.Size = 8;
    Parameter.TheArch = Arch::X64;
    MedBlock Source;
    Source.Id = 0;
    Source.StartAddr = Func.Entry;
    Source.Ops = {op(NdOp::RETURN, none(), {MedVar::makeConst(7, 8)})};
    if (Mode == OriginalParameterUse)
      Source.Ops[0].Inputs[0] = Parameter;
    Func.Blocks.push_back(std::move(Source));
    if (Mode == ExceptionalObserver) {
      Func.ExceptionMetadata.emplace();
      Func.ExceptionMetadata->Personality = ExceptionPersonality::Unknown;
    }
    const auto SP = NdVar::reg(x86reg::RSP, 8);
    const auto AX = NdVar::reg(x86reg::RAX, 8);
    const auto CX = NdVar::reg(x86reg::RCX, 8);
    const auto Address = NdVar::tmp(0x10000, 8);
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    va_t PC = Func.Entry;
    const auto Add = [&](NdOp Opcode, NdVar Output,
                         std::initializer_list<NdVar> Inputs) {
      LowOp Op;
      Op.Addr = PC;
      Op.Seq = Block.Ops.empty() || Block.Ops.back().Addr != PC
                   ? 0
                   : Block.Ops.back().Seq + 1;
      Op.Opcode = Opcode;
      Op.Output = Output;
      for (const auto &Input : Inputs)
        Op.addInput(Input);
      Block.Ops.push_back(Op);
    };
    const auto Slot = [&](int64_t Offset = 40) {
      Add(NdOp::INT_ADD, Address, {SP, NdVar::cst(Offset, 8)});
    };
    const auto UnknownRead = [&] {
      Add(NdOp::LOAD, AX, {CX});
      ++PC;
    };
    const auto Call = [&] {
      Add(NdOp::CALL, AX, {NdVar::cst(0x3000, 8)});
      ++PC;
    };
    Slot();
    if (Mode == ReadThenWrite) {
      Add(NdOp::LOAD, AX, {Address});
      ++PC;
      Slot();
    }
    if (Mode == UnknownReadBefore) {
      UnknownRead();
      Slot();
    }
    if (Mode == CallBefore) {
      Call();
      Slot();
    }
    const bool Partial = Mode == PartialThenFullRead ||
                         Mode == PartialThenPartialRead ||
                         Mode == SplitWrites || Mode == IncompleteSplit;
    if (Mode == AliasedWrite)
      Add(NdOp::COPY, CX, {Address});
    if (Mode == TruncatedAddress)
      Add(NdOp::COPY, NdVar::tmp(Address.Offset, 4), {NdVar::scalar(0, 4)});
    Add(NdOp::STORE, {},
        {Mode == AliasedWrite ? CX : Address,
         NdVar::scalar(7, Partial ? 4 : 8)});
    if (Mode == OrderedWrite)
      Block.Ops.back().MemoryOrdering = NdMemoryOrdering::Release;
    if (Mode == ForeignAddressSpace)
      Block.Ops.back().MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
    ++PC;
    if (Mode == SplitWrites || Mode == IncompleteSplit) {
      Slot(44);
      Add(NdOp::STORE, {},
          {Address, NdVar::scalar(9, Mode == SplitWrites ? 4 : 2)});
      ++PC;
    }
    if (Mode == UnknownReadAfter || Mode == DisconnectedCycle)
      UnknownRead();
    if (Mode == CallAfter)
      Call();
    Slot();
    Add(NdOp::LOAD,
        NdVar::reg(x86reg::RAX, Mode == PartialThenPartialRead ? 4 : 8),
        {Address});
    ++PC;
    if (Mode == AliasedWrite) {
      Add(NdOp::COPY, CX, {NdVar::scalar(0, 8)});
      ++PC;
    }
    Add(NdOp::RETURN, {}, {AX});
    Block.EndAddr = PC + 1;
    if (Mode == MissingEdge)
      Block.Succs = {1};
    std::vector<LowBlock> Original{Block};
    if (Mode == DisconnectedCycle) {
      LowBlock Other;
      Other.Id = 1;
      Other.StartAddr = 0x1100;
      Other.EndAddr = 0x1101;
      Other.Preds = Other.Succs = {1};
      LowOp Branch;
      Branch.Addr = Other.StartAddr;
      Branch.Opcode = NdOp::BRANCH;
      Branch.addInput(NdVar::cst(Other.StartAddr, 8));
      Other.Ops.push_back(Branch);
      Original.push_back(std::move(Other));
    }
    size_t Budget = Mode == ExhaustedWork ? 1 : 4096;
    const bool Unread = Mode == FullThenRead ||
                        Mode == PartialThenPartialRead ||
                        Mode == UnknownReadAfter || Mode == CallAfter ||
                        Mode == SplitWrites || Mode == AliasedWrite;
    EXPECT_EQ(unobservedSourceStackParameters(Func, Original, {}, Budget),
              Unread ? std::set<unsigned>{4} : std::set<unsigned>{});
  }
}

TEST(SourceStackSpills, StackParameterOverwritesMeetAcrossEveryPath) {
  for (unsigned Mode = 0; Mode < 9; ++Mode)
    for (bool Reversed : {false, true}) {
      SCOPED_TRACE(Mode);
      SCOPED_TRACE(Reversed);
      MedFunc Func;
      Func.Entry = 0x1000;
      Func.CC = CallingConv::Win64;
      Func.Params.resize(5);
      auto &Parameter = Func.Params[4];
      Parameter.Kind = MedVar::Param;
      Parameter.Id = 4;
      Parameter.RegOff = kNoParamReg;
      Parameter.Size = 8;
      Parameter.TheArch = Arch::X64;
      MedBlock Source;
      Source.Id = 0;
      Source.StartAddr = Func.Entry;
      Source.Ops = {op(NdOp::RETURN, none(), {MedVar::makeConst(7, 8)})};
      Func.Blocks.push_back(std::move(Source));
      const auto SP = NdVar::reg(x86reg::RSP, 8);
      const auto AX = NdVar::reg(x86reg::RAX, 8);
      const auto Address = NdVar::tmp(0x10000, 8);
      const auto Low = [](va_t PC, NdOp Opcode, NdVar Output,
                          std::initializer_list<NdVar> Inputs) {
        LowOp Op;
        Op.Addr = PC;
        Op.Opcode = Opcode;
        Op.Output = Output;
        for (const auto &Input : Inputs)
          Op.addInput(Input);
        return Op;
      };
      std::vector<LowBlock> Blocks(4);
      for (unsigned I = 0; I < Blocks.size(); ++I) {
        Blocks[I].Id = I;
        Blocks[I].StartAddr = 0x1000 + I * 16;
        Blocks[I].EndAddr = Blocks[I].StartAddr + 16;
      }
      Blocks[0].Succs = {1, 2};
      Blocks[0].Ops = {Low(0x1000, NdOp::COND_BR, {},
                           {NdVar::cst(0x1020, 8), NdVar::reg(x86reg::ZF, 1)})};
      for (unsigned I : {1u, 2u}) {
        auto &B = Blocks[I];
        B.Preds = {0};
        B.Succs = {3};
        const bool Half = Mode == 1 ? I == 2 : Mode == 2 || Mode == 3;
        const unsigned Offset = Mode == 3 && I == 2 ? 44 : 40;
        B.Ops = {Low(B.StartAddr, NdOp::INT_ADD, Address,
                     {SP, NdVar::cst(Offset, 8)}),
                 Low(B.StartAddr, NdOp::STORE, {},
                     {Address, NdVar::scalar(7, Half ? 4 : 8)})};
        if (Mode == 4 && I == 2)
          B.Ops.insert(B.Ops.begin() + 1,
                       Low(B.StartAddr, NdOp::LOAD, AX, {Address}));
        if (Mode == 5 || Mode == 6) {
          if (I == 1)
            B.Ops.push_back(Low(B.StartAddr + 4, NdOp::LOAD, AX,
                                {NdVar::reg(x86reg::RCX, 8)}));
          else if (Mode == 6)
            B.Ops.erase(B.Ops.begin() + 1);
        }
        B.Ops.push_back(
            Low(B.StartAddr + 8, NdOp::BRANCH, {}, {NdVar::cst(0x1030, 8)}));
        if (Mode == 7)
          B.Ops.erase(B.Ops.begin() + 1);
      }
      Blocks[3].Preds = {1, 2};
      Blocks[3].Ops = {
          Low(0x1030, NdOp::INT_ADD, Address, {SP, NdVar::cst(40, 8)}),
          Low(0x1030, NdOp::LOAD,
              NdVar::reg(x86reg::RAX, Mode == 2 || Mode == 3 ? 4 : 8),
              {Address}),
          Low(0x1038, NdOp::RETURN, {}, {AX})};
      if (Mode >= 7) {
        // A backedge overwrite cannot erase the first iteration's read.
        Blocks[3].Preds.push_back(3);
        Blocks[3].Succs = {3, 4};
        Blocks[3].Ops.pop_back();
        Blocks[3].Ops.push_back(
            Low(0x1034, NdOp::INT_ADD, Address, {SP, NdVar::cst(40, 8)}));
        Blocks[3].Ops.push_back(
            Low(0x1034, NdOp::STORE, {}, {Address, NdVar::scalar(7, 8)}));
        Blocks[3].Ops.push_back(
            Low(0x1038, NdOp::COND_BR, {},
                {NdVar::cst(0x1030, 8), NdVar::reg(x86reg::ZF, 1)}));
        auto &Exit = Blocks.emplace_back();
        Exit.Id = 4;
        Exit.StartAddr = 0x1040;
        Exit.EndAddr = 0x1041;
        Exit.Preds = {3};
        Exit.Ops = {Low(0x1040, NdOp::RETURN, {}, {AX})};
      }
      if (Reversed)
        std::swap(Blocks[1], Blocks[2]);
      size_t Budget = 4096;
      EXPECT_EQ(unobservedSourceStackParameters(Func, Blocks, {}, Budget),
                Mode == 0 || Mode == 2 || Mode == 5 || Mode == 8
                    ? std::set<unsigned>{4}
                    : std::set<unsigned>{});
    }
}

TEST(SourceStackSpills, StackParameterHolesRequireEveryOriginalPath) {
  for (unsigned Mode = 0; Mode < 49; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params.resize(7);
    for (unsigned P = 4; P < Func.Params.size(); ++P) {
      auto &Parameter = Func.Params[P];
      Parameter.Kind = MedVar::Param;
      Parameter.Id = P;
      Parameter.RegOff = kNoParamReg;
      Parameter.Size = 8;
      Parameter.TheArch = Arch::X64;
    }
    Func.Blocks.resize(4);
    std::vector<LowBlock> Original(4);
    for (unsigned I = 0; I < 4; ++I) {
      Func.Blocks[I].Id = Original[I].Id = I;
      Func.Blocks[I].StartAddr = Original[I].StartAddr = 0x1000 + 16 * I;
      Original[I].EndAddr = 0x1010 + 16 * I;
    }
    Original[0].Succs = {1, 2};
    Original[1].Preds = Original[2].Preds = {0};
    Original[1].Succs = Original[2].Succs = {3};
    Original[3].Preds = {1, 2};
    for (unsigned I = 0; I < 4; ++I) {
      Func.Blocks[I].Preds = Original[I].Preds;
      Func.Blocks[I].Succs = Original[I].Succs;
    }
    auto Call = op(NdOp::CALL, temp(10), {MedVar::makeConst(0x3000, 8)});
    Call.Addr = 0x1030;
    Call.OriginSeq = 0;
    Call.CalleeRegisterArgs = Call.CalleeVectorArgs = Call.CalleeStackArgs = 0;
    Func.Blocks[1].Ops = {op(NdOp::COPY, temp(11), {Func.Params[5]})};
    Func.Blocks[2].Ops = {op(NdOp::COPY, temp(12), {Func.Params[6]})};
    Func.Blocks[3].Ops = {Call, op(NdOp::RETURN, none(), {temp(10)})};
    const auto SP = NdVar::reg(x86reg::RSP, 8);
    const auto RAX = NdVar::reg(x86reg::RAX, 8);
    const auto RCX = NdVar::reg(x86reg::RCX, 8);
    const auto CF = NdVar::reg(x86reg::CF, 1);
    const auto Address = NdVar::tmp(0x10000, 8);
    const auto Low = [](va_t PC, NdOp Opcode, NdVar Output,
                        std::initializer_list<NdVar> Inputs) {
      LowOp Result;
      Result.Addr = PC;
      Result.Opcode = Opcode;
      Result.Output = Output;
      for (const auto &V : Inputs)
        Result.addInput(V);
      return Result;
    };
    Original[0].Ops = {
        Low(0x1000, NdOp::INT_SUB, SP, {SP, NdVar::cst(40, 8)}),
        Low(0x1004, NdOp::COND_BR, {}, {NdVar::cst(0x1020, 8), RCX})};
    for (unsigned I : {1u, 2u}) {
      const va_t PC = Original[I].StartAddr;
      Original[I].Ops = {
          Low(PC, NdOp::INT_ADD, Address, {SP, NdVar::cst(80 + I * 8, 8)}),
          Low(PC, NdOp::LOAD, RAX, {Address}),
          Low(PC + 4, NdOp::BRANCH, {}, {NdVar::cst(0x1030, 8)})};
    }
    Original[3].Ops = {Low(0x1030, NdOp::CALL, RAX, {NdVar::cst(0x3000, 8)}),
                       Low(0x1034, NdOp::INT_ADD, SP, {SP, NdVar::cst(40, 8)}),
                       Low(0x1038, NdOp::RETURN, {}, {RAX})};
    if (Mode == 1)
      Original[2].Ops[0].Inputs[1].Offset = 80;
    if (Mode == 2) {
      Original[2].Ops[0].Inputs[1].Offset = 79;
      Original[2].Ops[1].Output.Size = 2;
    }
    if (Mode == 3)
      std::swap(Original[1], Original[2]);
    if (Mode == 4)
      Original[0].Succs = {1};
    if (Mode == 5)
      Original[2].Preds.clear();
    if (Mode == 6)
      Original[3].Preds.push_back(1);
    if (Mode == 7)
      Original[2].Id = 1;
    if (Mode == 8)
      Original[2].StartAddr = 0x1010;
    if (Mode == 9)
      Original[0].Ops.back().Inputs[0] = RCX;
    if (Mode == 10)
      Original[0].Ops.back().NumInputs = 1;
    if (Mode == 11)
      Func.Blocks[3].Ops[0].Inputs[0].ConstVal += 8;
    if (Mode == 12)
      Func.Blocks[3].Ops[0].OriginSeq = 1;
    if (Mode == 13)
      Func.Blocks[3].Ops[0].CalleeStackArgs = 15;
    if (Mode == 14)
      Func.Blocks[3].Ops[0].IsTailCall = true;
    if (Mode == 15)
      Original[1].Ops.insert(Original[1].Ops.begin(),
                             Low(0x1010, NdOp::COPY, RCX, {SP}));
    if (Mode == 16 || Mode == 17 || Mode == 18) {
      // The untainted arm reaches the join first. The later predecessor must
      // revisit it; clearing the flag on only one arm is insufficient.
      Original[1].Ops.insert(
          Original[1].Ops.begin(),
          Low(0x1010, NdOp::INT_EQUAL, CF, {SP, NdVar::scalar(0, 8)}));
      Original[2].Ops.insert(
          Original[2].Ops.begin(),
          Low(0x1020, NdOp::COPY, CF, {NdVar::scalar(0, 1)}));
      if (Mode == 17)
        Original[1].Ops.insert(
            Original[1].Ops.begin() + 1,
            Low(0x1010, NdOp::COPY, CF, {NdVar::scalar(0, 1)}));
      const auto Read =
          Low(0x1030, NdOp::COPY, NdVar::reg(x86reg::RCX, 1), {CF});
      Original[3].Ops.insert(Original[3].Ops.begin() + (Mode == 18 ? 1 : 0),
                             Read);
    }
    if (Mode == 19)
      Original[1].Ops.insert(
          Original[1].Ops.begin(),
          Low(0x1010, NdOp::INT_SUB, SP, {SP, NdVar::scalar(8, 8)}));
    if (Mode == 20 || Mode == 21) {
      Original[2].Ops.back() =
          Low(0x1024, NdOp::COND_BR, {}, {NdVar::cst(0x1020, 8), RCX});
      Original[2].Succs = {2, 3};
      Original[2].Preds.push_back(2);
      if (Mode == 21)
        Original[2].Ops.insert(
            Original[2].Ops.begin(),
            Low(0x1020, NdOp::INT_SUB, SP, {SP, NdVar::scalar(8, 8)}));
    }
    if (Mode == 22)
      Func.Blocks[3].Ops[0].CalleeStackArgs = -1;
    if (Mode == 23)
      Original[3].Ops.pop_back();
    if (Mode == 24)
      Original[2].ExceptionalSuccs.resize(1);
    if (Mode == 25)
      Func.Blocks[2].ExceptionalPreds.resize(1);
    if (Mode == 26) {
      PhiNode Phi;
      Phi.Output = temp(20);
      Phi.Args = {{1, Func.Params[4]}, {2, Func.Params[4]}};
      Func.Blocks[3].Phis.push_back(Phi);
    }
    if (Mode == 27) {
      MedCallInfo Info;
      Info.BlockId = 3;
      Info.OpIdx = 0;
      Info.Args = {Func.Params[4]};
      Func.CallInfos.push_back(Info);
    }
    if (Mode == 28) {
      MedCallClobber Clobber;
      Clobber.PreservedInput = Func.Params[4];
      Func.CallClobbers.push_back(Clobber);
    }
    if (Mode == 30)
      Original[2].Ops[1].Inputs[0] = RCX;
    if (Mode == 31)
      Original[2].Ops[1] = Low(0x1020, NdOp::STORE, {}, {Address, SP});
    if (Mode == 32)
      Original[0].Ops[0].Output.Size = 4;
    if (Mode == 33)
      Func.Blocks[3].Ops.erase(Func.Blocks[3].Ops.begin());
    if (Mode == 34)
      Original[1].Ops.insert(Original[1].Ops.begin(),
                             Low(0x1010, NdOp::RETURN, {}, {RAX}));
    if (Mode == 35)
      Original[2].Ops[1].Addr = 0x1040;
    if (Mode == 36) {
      auto &Unreachable = Original.emplace_back();
      Unreachable.Id = 4;
      Unreachable.StartAddr = 0x1040;
      Unreachable.EndAddr = 0x1050;
      Unreachable.Preds = Unreachable.Succs = {4};
      Unreachable.Ops = {
          Low(0x1040, NdOp::BRANCH, {}, {NdVar::cst(0x1040, 8)})};
    }
    if (Mode == 37)
      Original[2].Ops.back().Opcode = NdOp::INDIR_BR;
    if (Mode == 38)
      Func.ModuleAnalysisRoots = {0x1000, 0x1020};
    if (Mode == 39)
      Original[2].Ops[1].MemoryOrdering = NdMemoryOrdering::Acquire;
    if (Mode == 40)
      Original[3].Ops.insert(Original[3].Ops.begin(), Original[3].Ops.front());
    if (Mode == 41)
      Original[2].Ops.insert(Original[2].Ops.begin() + 1,
                             Low(0x1020, NdOp::COPY,
                                 NdVar::tmp(Address.Offset + 1, 1),
                                 {NdVar::scalar(0, 1)}));
    if (Mode == 42)
      Original[2].Ops[1].Addr += 1;
    if (Mode == 43)
      Original[2].Ops.insert(Original[2].Ops.begin() + 1,
                             Low(0x1020, NdOp::COPY, NdVar::reg(x86reg::RCX, 1),
                                 {NdVar::tmp(Address.Offset + 1, 1)}));
    if (Mode == 44)
      Original[2].Ops.insert(Original[2].Ops.begin(),
                             Low(0x1020, NdOp::COPY,
                                 NdVar::tmp(Address.Offset + 1, 1),
                                 {NdVar::scalar(0, 1)}));
    if (Mode == 45)
      Original[1].EndAddr = 0x1021;
    if (Mode == 46)
      Original[0].Ops.back().Inputs[0].Offset = 0x1030;
    if (Mode == 47)
      Original[0].EndAddr = 0x1011;
    if (Mode == 48)
      Func.Blocks[2].Ops[0].Inputs[0] = Func.Params[4];
    size_t Budget = Mode == 29 ? 1 : 4096;
    const auto Expected =
        Mode == 0 || Mode == 3 || Mode == 17 || Mode == 20 || Mode == 44
            ? std::set<unsigned>{4}
            : std::set<unsigned>{};
    EXPECT_EQ(unobservedSourceStackParameters(Func, Original, {0x3000}, Budget),
              Expected);
    if (Mode == 0) {
      const size_t Used = 4096 - Budget;
      Budget = Used;
      EXPECT_EQ(
          unobservedSourceStackParameters(Func, Original, {0x3000}, Budget),
          Expected);
      EXPECT_EQ(Budget, 0u);
      Budget = Used - 1;
      EXPECT_TRUE(
          unobservedSourceStackParameters(Func, Original, {0x3000}, Budget)
              .empty());
    }
  }
}

TEST(SourceStackSpills, StackParameterHolesKeepExactImageReadProvenance) {
  for (unsigned Mode = 0; Mode != 32; ++Mode) {
    SCOPED_TRACE(Mode);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits64;
    Segment Storage;
    Storage.VA = 0x2000;
    Storage.Size = Storage.FileSz = 16;
    Storage.Data.resize(16);
    Storage.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Image.Segments.push_back(Storage);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params.resize(6);
    for (unsigned P = 4; P != 6; ++P) {
      auto &Parameter = Func.Params[P];
      Parameter.Kind = MedVar::Param;
      Parameter.Id = P;
      Parameter.RegOff = kNoParamReg;
      Parameter.Size = 8;
      Parameter.TheArch = Arch::X64;
    }
    Func.Blocks.resize(1);
    Func.Blocks[0].StartAddr = Func.Entry;
    Func.Blocks[0].Ops = {op(NdOp::COPY, temp(10), {Func.Params[5]})};
    const auto SP = NdVar::reg(x86reg::RSP, 8);
    const auto RAX = NdVar::reg(x86reg::RAX, 8);
    const auto Address = NdVar::tmp(0x10000, 8);
    const auto Low = [](va_t PC, NdOp Opcode, NdVar Output,
                        std::initializer_list<NdVar> Inputs) {
      LowOp Result;
      Result.Addr = PC;
      Result.Opcode = Opcode;
      Result.Output = Output;
      for (const auto &V : Inputs)
        Result.addInput(V);
      return Result;
    };
    LowBlock Original;
    Original.StartAddr = Func.Entry;
    Original.EndAddr = 0x1010;
    Original.Ops = {
        Low(0x1000, NdOp::INT_ADD, Address, {SP, NdVar::scalar(48, 8)}),
        Low(0x1000, NdOp::LOAD, NdVar::reg(x86reg::R8, 8), {Address}),
        Low(0x1004, NdOp::COPY, Address, {NdVar::address(0x1FF8, 8)}),
        Low(0x1004, NdOp::INT_ADD, Address, {Address, NdVar::scalar(8, 8)}),
        Low(0x1004, NdOp::LOAD, RAX, {Address}),
        Low(0x100F, NdOp::RETURN, {}, {RAX})};
    if (Mode == 1)
      Original.Ops[4].Inputs[0] = NdVar::dataAddress(0x2000, 8, 0x2000);
    if (Mode == 2) {
      const auto Copy = NdVar::tmp(0x10008, 8);
      Original.Ops[4].Inputs[0] = Copy;
      Original.Ops.insert(Original.Ops.begin() + 4,
                          Low(0x1004, NdOp::COPY, Copy, {Address}));
    }
    if (Mode == 3 || Mode == 4) {
      Original.Ops[2].Inputs[0].Offset = 0x2008;
      if (Mode == 3)
        Original.Ops[3].Opcode = NdOp::INT_SUB;
      else
        Original.Ops[3].Inputs[1].Offset = uint64_t(-8);
    }
    if (Mode == 5)
      Original.Ops[2].Inputs[0].Provenance = ConstantAddressProvenance::Scalar;
    if (Mode == 6)
      Original.Ops[2].Inputs[0].Provenance = ConstantAddressProvenance::Unknown;
    if (Mode == 7)
      Original.Ops[2].Inputs[0].Provenance =
          ConstantAddressProvenance::AddressFragment;
    if (Mode == 8)
      Original.Ops[2].Inputs[0].Provenance =
          ConstantAddressProvenance::CodeAddress;
    if (Mode == 10)
      Original.Ops[2].Inputs[0].AddressOwnerVA = 0x3000;
    if (Mode == 11)
      Original.Ops[3].Inputs[1].Offset = 17;
    if (Mode == 12)
      Image.Segments[0].Data.resize(7);
    if (Mode == 13)
      Original.Ops[4].MemoryOrdering = NdMemoryOrdering::Acquire;
    if (Mode == 14)
      Original.Ops[4].MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
    if (Mode == 15 || Mode == 16)
      Original.Ops[4] = Low(0x1004, NdOp::STORE, {},
                            {Address, Mode == 15 ? NdVar::scalar(0, 8) : SP});
    if (Mode == 17)
      Original.Ops.insert(Original.Ops.begin() + 4,
                          Low(0x1004, NdOp::COPY,
                              NdVar::tmp(Address.Offset + 2, 1),
                              {NdVar::scalar(0, 1)}));
    if (Mode == 18)
      Original.Ops[4].Inputs[0] = NdVar::tmp(Address.Offset + 1, 7);
    if (Mode == 19)
      Original.Ops[4].Addr = 0x1005;
    if (Mode == 20)
      Original.Ops[2].Inputs[0].Size = Original.Ops[2].Output.Size = 4;
    if (Mode == 21)
      Original.Ops.insert(Original.Ops.begin() + 5,
                          Low(0x1006, NdOp::LOAD, RAX, {RAX}));
    if (Mode == 22) {
      Original.Ops[3].Output = RAX;
      Original.Ops[4].Inputs[0] = RAX;
    }
    if (Mode == 23)
      Original.Ops.insert(
          Original.Ops.begin() + 4,
          Low(0x1004, NdOp::COPY, Address, {NdVar::scalar(0x2000, 8)}));
    if (Mode == 24) {
      Storage.VA = 0x2010;
      Image.Segments.push_back(Storage);
      Original.Ops[2].Inputs[0] = NdVar::dataAddress(0x2000, 8, 0x2000);
      Original.Ops[3].Inputs[1].Offset = 16;
    }
    if (Mode == 25) {
      Image.Segments[0].VA = uint64_t{1} << 63;
      Original.Ops[2].Inputs[0].Offset = INT64_MAX;
      Original.Ops[3].Inputs[1].Offset = 1;
    }
    if (Mode == 26)
      Original.Ops[4].Output.Size = 0;
    if (Mode == 28) {
      Original.Ops[2].Inputs[0] = NdVar::dataAddress(0x2000, 8, 0x2000);
    }
    if (Mode == 29)
      Original.Ops[3].Inputs[1].Provenance = ConstantAddressProvenance::Unknown;
    if (Mode == 30)
      Original.Ops[0].Inputs[1].Offset = 40;
    if (Mode == 31)
      Image.Segments[0].Flags =
          SegmentFlags::Readable | SegmentFlags::Executable;
    const auto Before = Original.Ops;
    const auto Expected =
        Mode <= 4 || Mode == 28 ? std::set<unsigned>{4} : std::set<unsigned>{};
    size_t Budget = Mode == 27 ? 1 : 4096;
    const BinaryImage *Current = Mode == 9 ? nullptr : &Image;
    EXPECT_EQ(
        unobservedSourceStackParameters(Func, {Original}, {}, Budget, Current),
        Expected);
    EXPECT_EQ(Original.Ops.size(), Before.size());
    for (size_t I = 0; I < Before.size(); ++I) {
      EXPECT_EQ(Original.Ops[I].Opcode, Before[I].Opcode);
      EXPECT_EQ(Original.Ops[I].Output, Before[I].Output);
    }
    if (Mode == 0) {
      const auto Used = 4096 - Budget;
      Budget = Used;
      EXPECT_EQ(unobservedSourceStackParameters(Func, {Original}, {}, Budget,
                                                Current),
                Expected);
      EXPECT_EQ(Budget, 0u);
      Budget = Used - 1;
      EXPECT_TRUE(
          unobservedSourceStackParameters(Func, {Original}, {}, Budget, Current)
              .empty());
    }
  }
}

TEST(SourceStackSpills, StackParameterHolesTrackPhysicalFrameAliases) {
  for (unsigned Mode = 0; Mode != 31; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    Func.Entry = 0x1000;
    Func.CC = CallingConv::Win64;
    Func.Params.resize(7);
    for (unsigned P = 4; P < Func.Params.size(); ++P) {
      auto &Parameter = Func.Params[P];
      Parameter.Kind = MedVar::Param;
      Parameter.Id = P;
      Parameter.RegOff = kNoParamReg;
      Parameter.Size = 8;
      Parameter.TheArch = Arch::X64;
    }
    Func.Blocks.resize(4);
    std::vector<LowBlock> Original(4);
    for (unsigned I = 0; I != 4; ++I) {
      Func.Blocks[I].Id = Original[I].Id = I;
      Func.Blocks[I].StartAddr = Original[I].StartAddr = 0x1000 + 16 * I;
      Original[I].EndAddr = 0x1010 + 16 * I;
    }
    Original[0].Succs = {1, 2};
    Original[1].Preds = Original[2].Preds = {0};
    Original[1].Succs = Original[2].Succs = {3};
    Original[3].Preds = {1, 2};
    for (unsigned I = 0; I != 4; ++I) {
      Func.Blocks[I].Preds = Original[I].Preds;
      Func.Blocks[I].Succs = Original[I].Succs;
    }
    Func.Blocks[1].Ops = {op(NdOp::COPY, temp(11), {Func.Params[5]})};
    Func.Blocks[2].Ops = {op(NdOp::COPY, temp(12), {Func.Params[6]})};
    const auto SP = NdVar::reg(x86reg::RSP, 8);
    const auto RAX = NdVar::reg(x86reg::RAX, 8);
    const auto RCX = NdVar::reg(x86reg::RCX, 8);
    const auto Alias = NdVar::reg(Mode == 25 ? x86reg::RAX : x86reg::R11, 8);
    const auto Address = NdVar::tmp(0x10000, 8);
    const auto Low = [](va_t PC, NdOp Opcode, NdVar Output,
                        std::initializer_list<NdVar> Inputs) {
      LowOp Result;
      Result.Addr = PC;
      Result.Opcode = Opcode;
      Result.Output = Output;
      for (const auto &V : Inputs)
        Result.addInput(V);
      return Result;
    };
    Original[0].Ops = {
        Low(0x1000, NdOp::COPY, Alias, {SP}),
        Low(0x1003, NdOp::INT_SUB, SP, {SP, NdVar::scalar(40, 8)}),
        Low(0x1007, NdOp::COND_BR, {}, {NdVar::cst(0x1020, 8), RCX})};
    for (unsigned I : {1u, 2u}) {
      const va_t PC = Original[I].StartAddr;
      Original[I].Ops = {
          Low(PC, NdOp::INT_ADD, Alias, {Alias, NdVar::scalar(8, 8)}),
          Low(PC + 4, NdOp::BRANCH, {}, {NdVar::cst(0x1030, 8)})};
    }
    Original[3].Ops = {
        Low(0x1034, NdOp::INT_ADD, Address, {Alias, NdVar::scalar(40, 8)}),
        Low(0x1034, NdOp::LOAD, RAX, {Address}),
        Low(0x1038, NdOp::COPY, Alias, {NdVar::scalar(0, 8)}),
        Low(0x103A, NdOp::INT_ADD, SP, {SP, NdVar::scalar(40, 8)}),
        Low(0x103E, NdOp::RETURN, {}, {RAX})};
    Original[3].StartAddr = Func.Blocks[3].StartAddr = 0x1030;
    // The first original operation must also own the join's start address.
    Original[3].Ops.insert(Original[3].Ops.begin(),
                           Low(0x1030, NdOp::COPY, RCX, {NdVar::scalar(0, 8)}));
    if (Mode == 1)
      Original[3].Ops[1].Inputs[1].Offset = 32;
    if (Mode == 2) {
      Original[3].Ops[1].Inputs[1].Offset = 31;
      Original[3].Ops[2].Output.Size = 2;
    }
    if (Mode == 3)
      Original[2].Ops[0].Inputs[1].Offset = 16;
    if (Mode == 4)
      Original[2].Ops[0] =
          Low(0x1020, NdOp::COPY, Alias, {NdVar::scalar(0, 8)});
    if (Mode == 5)
      Original[2].Ops.insert(Original[2].Ops.begin() + 1,
                             Low(0x1023, NdOp::STORE, {}, {SP, Alias}));
    if (Mode == 6)
      Original[3].Ops[3] = Low(0x1038, NdOp::COPY, RAX, {Alias});
    if (Mode == 7)
      Original[3].Ops[3] = Low(0x1038, NdOp::COPY, RCX, {Alias});
    if (Mode == 6 || Mode == 7)
      Original[3].Ops.insert(
          Original[3].Ops.begin() + 4,
          Low(0x1039, NdOp::COPY, Alias, {NdVar::scalar(0, 8)}));
    if (Mode == 8) {
      Original[2].Ops[0].Opcode = NdOp::INT_SUB;
      Original[1].Ops[0].Opcode = NdOp::INT_SUB;
      Original[3].Ops[1].Inputs[1].Offset = 56;
    }
    if (Mode == 9)
      std::swap(Original[1], Original[2]);
    if (Mode == 10 || Mode == 11 || Mode == 12) {
      auto Narrow = Alias;
      Narrow.Size = Mode == 12 ? 1 : 4;
      if (Mode == 12)
        ++Narrow.Offset;
      Original[3].Ops.insert(
          Original[3].Ops.begin() + 1,
          Low(0x1031, NdOp::COPY, Narrow, {NdVar::scalar(0, Narrow.Size)}));
      if (Mode == 11)
        Original[3].Ops.insert(Original[3].Ops.begin() + 2,
                               Low(0x1032, NdOp::COPY, Alias, {SP}));
      if (Mode == 11)
        Original[3].Ops[3].Inputs[1].Offset = 88;
    }
    if (Mode == 13 || Mode == 14) {
      auto Narrow = Alias;
      Narrow.Size = 4;
      Original[3].Ops[3] =
          Low(0x1038, NdOp::COPY, Narrow, {NdVar::scalar(0, 4)});
      if (Mode == 14)
        Original[3].Ops.insert(Original[3].Ops.begin() + 4,
                               Low(0x1038, NdOp::INT_ZEXT, Alias, {Narrow}));
    }
    if (Mode == 15) {
      Original[2].Ops[0] = Low(0x1020, NdOp::COPY, RCX, {NdVar::scalar(0, 8)});
      Original[2].Ops.back() =
          Low(0x1024, NdOp::COND_BR, {}, {NdVar::cst(0x1020, 8), RCX});
      Original[2].Succs = {2, 3};
      Original[2].Preds.push_back(2);
      Original[1].Ops[0].Inputs[1].Offset = 0;
      Original[3].Ops[1].Inputs[1].Offset = 48;
    }
    if (Mode == 16) {
      Original[2].Ops.back() =
          Low(0x1024, NdOp::COND_BR, {}, {NdVar::cst(0x1020, 8), RCX});
      Original[2].Succs = {2, 3};
      Original[2].Preds.push_back(2);
    }
    if (Mode >= 17 && Mode <= 26) {
      Original[3].Ops[0] =
          Low(0x1030, NdOp::CALL, RAX, {NdVar::cst(0x3000, 8)});
      auto Call = op(NdOp::CALL, temp(10), {MedVar::makeConst(0x3000, 8)});
      Call.Addr = 0x1030;
      Call.OriginSeq = 0;
      Call.CallSiteId = 1;
      Call.CalleeRegisterArgs = Call.CalleeVectorArgs = Call.CalleeStackArgs =
          0;
      Call.CallPreservedGPRs = GPRFamilyMask{1}
                               << *gprFamilyOf(Arch::X64, Alias.Offset);
      MedCallUnreadRegisters Proof;
      Proof.Target = 0x3000;
      Proof.Instruction = Call.Addr;
      Proof.OriginSeq = Call.OriginSeq;
      Proof.Families = Call.CallPreservedGPRs;
      if (Mode == 18)
        Proof.Families = 0;
      if (Mode == 19)
        Proof.Target += 8;
      if (Mode == 20)
        ++Proof.Instruction;
      if (Mode == 21)
        ++Proof.OriginSeq;
      if (Mode == 22)
        Call.CallSiteId = 0;
      if (Mode == 23 || Mode == 24)
        Call.CallPreservedGPRs = 0;
      if (Mode == 24) {
        Original[3].Ops[1].Inputs[0] = SP;
        Original[3].Ops[1].Inputs[1].Offset = 88;
      }
      if (Mode == 25) {
        Original[3].Ops[0].Output = Alias;
        Original[3].Ops[1].Inputs[0] = SP;
        Original[3].Ops[1].Inputs[1].Offset = 88;
        Call.CallPreservedGPRs = 0;
      }
      Func.Blocks[3].Ops = {Call};
      if (Mode != 26)
        Func.CallUnreadRegisters.emplace(1, Proof);
    }
    if (Mode == 27)
      Original[3].Ops[2].MemoryOrdering = NdMemoryOrdering::Acquire;
    if (Mode == 28)
      Original[3].Ops[1].Inputs[1].Offset = INT64_MAX;
    if (Mode == 29) {
      Original[3].Ops.erase(Original[3].Ops.begin() + 3);
      for (unsigned I = 0; I < 8; ++I)
        Original[3].Ops.insert(Original[3].Ops.begin() + 3 + I,
                               Low(0x1038, NdOp::COPY,
                                   NdVar::reg(Alias.Offset + I, 1),
                                   {NdVar::scalar(0, 1)}));
    }
    size_t Budget = Mode == 30 ? 1 : 8192;
    const auto Expected = Mode == 0 || Mode == 8 || Mode == 9 || Mode == 11 ||
                                  Mode == 14 || Mode == 15 || Mode == 17 ||
                                  Mode == 24 || Mode == 29
                              ? std::set<unsigned>{4}
                              : std::set<unsigned>{};
    EXPECT_EQ(unobservedSourceStackParameters(Func, Original, {0x3000}, Budget),
              Expected);
    if (Mode == 0) {
      const size_t Used = 8192 - Budget;
      Budget = Used;
      EXPECT_EQ(
          unobservedSourceStackParameters(Func, Original, {0x3000}, Budget),
          Expected);
      EXPECT_EQ(Budget, 0u);
      Budget = Used - 1;
      EXPECT_TRUE(
          unobservedSourceStackParameters(Func, Original, {0x3000}, Budget)
              .empty());
    }
  }
}

TEST(SourceStackSpills, AReintroducedRegisterInputStillReachesImplicitCalls) {
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.CC = CallingConv::Win64;
  Func.FrameSize = 40;
  Func.Params = {rcx(0)};
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  const auto Home = temp(10);
  Block.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
               op(NdOp::COPY, rcx(0), {rcx(0)}),
               op(NdOp::INT_ADD, Home, {sp(0), MedVar::makeConst(8, 8)}),
               op(NdOp::STORE, none(), {Home, rcx(0)}),
               op(NdOp::STORE, none(), {Home, MedVar::makeConst(0, 8)}),
               op(NdOp::COPY, rcx(1), {MedVar::makeConst(42, 8)}),
               op(NdOp::COPY, rcx(2), {rcx(0)}),
               op(NdOp::CALL, temp(11), {MedVar::makeConst(0x3000, 8)}),
               op(NdOp::RETURN, none(), {MedVar::makeConst(0, 8)})};
  Func.Blocks.push_back(std::move(Block));
  markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
  EXPECT_TRUE(unobservedSourceSpillParameters(Func).empty());
}

TEST(SourceStackSpills, ADiscardedSpillDoesNotEraseADynamicCallTarget) {
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.CC = CallingConv::Win64;
  Func.FrameSize = 40;
  Func.Params = {rcx(0)};
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  const auto Home = temp(10), Target = temp(11);
  Block.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
               op(NdOp::COPY, rcx(0), {rcx(0)}),
               op(NdOp::INT_ADD, Home, {sp(0), MedVar::makeConst(8, 8)}),
               op(NdOp::STORE, none(), {Home, rcx(0)}),
               op(NdOp::STORE, none(), {Home, MedVar::makeConst(0, 8)}),
               op(NdOp::COPY, Target, {rcx(0)}),
               op(NdOp::COPY, rcx(1), {MedVar::makeConst(0, 8)}),
               op(NdOp::CALL, temp(12), {Target}),
               op(NdOp::RETURN, none(), {MedVar::makeConst(0, 8)})};
  Func.Blocks.push_back(std::move(Block));
  markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
  ASSERT_TRUE(Func.Blocks[0].Ops[3].PrologueSave);
  EXPECT_TRUE(unobservedSourceSpillParameters(Func).empty());
}

TEST(SourceStackSpills, ConstantPrefixesNeverEvaluateUnavailableNeighbors) {
  for (unsigned Mode = 0; Mode < 10; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func;
    MedBlock Block;
    Block.Id = 0;
    MedVar High = temp(1), Low = temp(2), Joined = temp(3), Copied = temp(4);
    High.Size = 7;
    Low.Size = 1;
    auto Literal = MedVar::makeConst(0x5A, 1);
    if (Mode == 3)
      Literal.Provenance = ConstantAddressProvenance::DataAddress;
    // This effect remains even when its loaded bytes are not call inputs.
    Block.Ops = {
        op(NdOp::LOAD, High, {MedVar::makeConst(0x2000, 8)}),
        op(NdOp::COPY, Low, {Literal}),
        op(NdOp::CONCAT, Joined,
           {High, Mode == 1 ? MedVar::makeUnspecified(1, Arch::X64) : Low}),
        op(NdOp::COPY, Copied, {Joined})};
    if (Mode == 4)
      Block.Ops[1].MemoryOrdering = NdMemoryOrdering::Acquire;
    if (Mode == 5)
      Block.Ops[3].Inputs[0] = Copied;
    auto Call = op(NdOp::CALL, temp(5),
                   {MedVar::makeConst(Mode == 6 ? 0x4000 : 0x3000, 8), Copied});
    MedCallInfo Info;
    Info.BlockId = 0;
    Info.OpIdx = Block.Ops.size();
    Info.TargetAddr = 0x3000;
    Info.Args = {Copied, MedVar::makeUnspecified(8, Arch::X64)};
    Info.IsIndirect = Mode == 7;
    Info.ArgumentsInCalleeRegisterOrder = Mode == 8;
    if (Mode == 9)
      Info.OpIdx = 0;
    Func.CallInfos.push_back(Info);
    Block.Ops.push_back(Call);
    Func.Blocks.push_back(std::move(Block));
    const auto Before = Func.CallInfos[0].Args;
    replaceKnownSourceCallArguments(Func, {{0x3000, {{0, Mode == 2 ? 2 : 1}}}});
    if (Mode == 0) {
      ASSERT_TRUE(Func.CallInfos[0].Args[0].isConst());
      EXPECT_EQ(Func.CallInfos[0].Args[0].ConstVal, 0x5Au);
      EXPECT_EQ(Func.CallInfos[0].Args[0].Size, 8u);
    } else {
      EXPECT_EQ(Func.CallInfos[0].Args[0], Before[0]);
    }
    EXPECT_EQ(Func.CallInfos[0].Args.size(), 2u);
    EXPECT_EQ(Func.CallInfos[0].Args[1], Before[1]);
    EXPECT_EQ(Func.Blocks[0].Ops.front().Opcode, NdOp::LOAD);
    EXPECT_EQ(Func.Blocks[0].Ops.back().Inputs[1], Copied);
  }
}

TEST(SourceStackSpills, FlagsTransfersDoNotObserveScratchButKeepTheirEffects) {
  for (Arch Architecture : {Arch::X86, Arch::X64})
    for (unsigned Mode = 0; Mode < 9; ++Mode) {
      SCOPED_TRACE(testing::Message() << unsigned(Architecture) << ':' << Mode);
      MedFunc Func = pushedRbx(CallingConv::Win64);
      auto &Ops = Func.Blocks[0].Ops;
      Ops.resize(5);
      for (auto &Op : Ops) {
        Op.Output.TheArch = Architecture;
        Op.Output.Size =
            Op.Output.Size ? getTargetRegInfo(Architecture).PointerSize : 0;
        for (unsigned I = 0; I < Op.NumInputs; ++I) {
          Op.Inputs[I].TheArch = Architecture;
          Op.Inputs[I].Size = getTargetRegInfo(Architecture).PointerSize;
        }
      }
      const auto Address = Ops[4].Inputs[0];
      const auto Width = getTargetRegInfo(Architecture).PointerSize;
      Ops[4].Inputs[1] = MedVar::makeUnspecified(Width, Architecture);
      auto Flags = temp(20);
      Flags.Size = Width;
      Flags.TheArch = Architecture;
      Ops.push_back(op(NdOp::INTRINSIC, Flags,
                       {MedVar::makeConst(unsigned(Intrinsic::Pushf), 2)}));
      Ops.push_back(
          op(NdOp::INTRINSIC, none(),
             {MedVar::makeConst(unsigned(Intrinsic::Popf), 2), Flags}));
      switch (Mode) {
      case 1: // An unrelated or unknown intrinsic remains a barrier.
        Ops[5].Inputs[0].ConstVal = 0xFFFF;
        break;
      case 2:
        Ops[5].Output.Size = 3;
        break;
      case 3:
        Ops[6].Inputs[1].Size = 3;
        break;
      case 4:
        Ops[6].NumInputs = 1;
        break;
      case 5:
        Ops[5].Inputs[0].Size = 8;
        break;
      case 6:
        Ops[5].IntrinsicOutputs.push_back(temp(30));
        break;
      case 7:
        Ops[6].MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
        break;
      case 8:
        Func.Blocks[0].ExceptionalSuccs.emplace_back(1, 0x2000);
        break;
      }
      Ops.push_back(
          op(NdOp::STORE, none(), {Address, MedVar::makeConst(19, Width)}));
      Ops.push_back(op(NdOp::RETURN, none(), {MedVar::makeConst(19, Width)}));
      markSourceStackAccesses(Func, Architecture, BinaryFormat::COFF);
      EXPECT_EQ(Ops[4].PrologueSave, Mode == 0);
      EXPECT_EQ(Ops[5].Opcode, NdOp::INTRINSIC);
      EXPECT_EQ(Ops[6].Opcode, NdOp::INTRINSIC);
      EXPECT_FALSE(Ops[5].Dead);
      EXPECT_FALSE(Ops[6].Dead);
      EXPECT_EQ(Ops.size(), 9u);
    }
}

TEST(SourceStackSpills, OnlyUnreadScratchRestoresCanBeIgnored) {
  for (unsigned Mode = 0; Mode < 16; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func = pushedRbx(CallingConv::Win64);
    auto &Ops = Func.Blocks[0].Ops;
    Ops[4].Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
    const auto Loaded = temp(10);
    auto Restored = reg(30, x86reg::R10, 1);
    // R10 is volatile and cannot be an ordinary ABI result.
    if (Mode == 1)
      Restored = rbx(2);
    if (Mode == 2)
      Restored.RegOff = getTargetRegInfo(Arch::X64).IntReturnReg;
    if (Mode == 3)
      Restored = sp(2);
    Ops[7] = op(NdOp::COPY, Restored, {Loaded});
    Ops[8] = op(NdOp::STORE, none(), {sp(1), MedVar::makeConst(19, 8)});
    Ops[9] = op(NdOp::RETURN, none(), {MedVar::makeConst(19, 8)});
    if (Mode == 4)
      Ops[9].Inputs[0] = Restored;
    if (Mode == 5) {
      PhiNode Phi;
      Phi.Output = temp(40);
      Phi.Args = {{0, Restored}};
      Func.Blocks[0].Phis.push_back(std::move(Phi));
    }
    if (Mode == 6) {
      MedCallClobber Clobber;
      Clobber.Value = temp(40);
      Clobber.PreservedInput = Restored;
      Clobber.PreservedPrefixSize = 4;
      Func.CallClobbers.push_back(Clobber);
    }
    if (Mode == 7)
      Ops.insert(Ops.begin() + 8,
                 op(NdOp::CALL, none(), {MedVar::makeConst(0x2000, 8), sp(1)}));
    if (Mode >= 8 && Mode <= 10) {
      // The slot is dead, but ABI recovery could still observe the restored
      // register at a later call. Only a complete register overwrite kills it.
      Ops.insert(Ops.end() - 1,
                 op(NdOp::CALL, none(), {MedVar::makeConst(0x2000, 8)}));
      if (Mode >= 9) {
        auto Overwritten = Restored;
        ++Overwritten.SSAVer;
        if (Mode == 10)
          Overwritten.Size = 4;
        Ops.insert(Ops.end() - 2, op(NdOp::COPY, Overwritten,
                                     {MedVar::makeConst(0, Overwritten.Size)}));
      }
    }
    if (Mode == 11) {
      Ops[7].Output.RegOff = x86reg::DF;
      Ops[7].Output.Size = 1;
    }
    if (Mode == 12)
      Func.MultiReturn.push_back({Restored.RegOff, Restored.Size, false});
    if (Mode == 13)
      Ops[9] = op(NdOp::INDIR_BR, none(), {MedVar::makeConst(0x2000, 8)});
    if (Mode == 14) {
      // A straight continuation kills the scratch register before its call.
      Ops[9] = op(NdOp::BRANCH, none(), {MedVar::makeConst(0x2000, 8)});
      Func.Blocks[0].Succs = {1};
      auto Overwritten = Restored;
      ++Overwritten.SSAVer;
      MedBlock Next;
      Next.Id = 1;
      Next.StartAddr = 0x2000;
      Next.Preds = {0};
      Next.Ops = {op(NdOp::COPY, Overwritten, {MedVar::makeConst(0, 8)}),
                  op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 8)}),
                  op(NdOp::RETURN, none(), {MedVar::makeConst(19, 8)})};
      Func.Blocks.push_back(std::move(Next));
    }
    if (Mode == 15)
      Ops[7].Output.RegOff = x86reg::RSI;
    markSourceStackAccesses(
        Func, Arch::X64, Mode == 15 ? BinaryFormat::ELF : BinaryFormat::COFF);
    EXPECT_EQ(Func.Blocks[0].Ops[4].PrologueSave,
              Mode == 0 || Mode == 9 || Mode == 14);
  }
}

TEST(SourceStackSpills, SecondaryIntegerRestoresUseTheSettledReturnContract) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Mode = 0; Mode != 4; ++Mode) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(Mode);
      MedFunc Func =
          pushedRbx(Format == BinaryFormat::COFF ? CallingConv::Win64
                                                 : CallingConv::SysV_AMD64);
      auto &Ops = Func.Blocks[0].Ops;
      Ops[4].Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
      const auto Restored = reg(30, Mode == 2 ? x86reg::RAX : x86reg::RDX, 1);
      Ops[7] = op(NdOp::COPY, Restored, {temp(10)});
      // The restored value cannot survive in memory. Its physical register
      // still matters when the settled result or an explicit reader uses it.
      Ops[8] = op(NdOp::STORE, none(), {sp(1), MedVar::makeConst(19, 8)});
      Ops[9] = op(NdOp::RETURN, none(), {MedVar::makeConst(19, 8)});
      if (Mode == 1)
        Func.MultiReturn = {{x86reg::RAX, 8, false}, {x86reg::RDX, 8, false}};
      if (Mode == 3)
        Ops[9].Inputs[0] = Restored;
      markSourceStackAccesses(Func, Arch::X64, Format);
      // Before return recovery, RDX may still become half of a pair.
      EXPECT_FALSE(save(Func).PrologueSave);
      markSettledSourceStackSpills(Func, Arch::X64, Format);
      EXPECT_EQ(save(Func).PrologueSave, Mode == 0);
      EXPECT_EQ(Func.Blocks[0].Ops.size(), 10u);
    }
}

TEST(SourceReturnRegisters, SettledIntegerResultsKeepTheirObservedBytes) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      const auto &TRI = getTargetRegInfo(Architecture);
      ASSERT_GE(TRI.IntReturnRegs.size(), 2u);
      const auto Secondary = TRI.IntReturnRegs[1];
      MedFunc Func;
      EXPECT_TRUE(sourceReturnReadsRegister(Func, TRI, Format, TRI.IntReturnReg,
                                            TRI.PointerSize));
      EXPECT_TRUE(sourceReturnReadsRegister(Func, TRI, Format, TRI.StackPointer,
                                            TRI.PointerSize));
      EXPECT_EQ(sourceReturnReadsRegister(Func, TRI, Format, Secondary,
                                          TRI.PointerSize),
                TRI.PointerSize < sizeof(uint64_t));
      Func.MultiReturn = {{TRI.IntReturnReg, TRI.PointerSize, false},
                          {Secondary, uint16_t(TRI.PointerSize / 2), false}};
      EXPECT_TRUE(sourceReturnReadsRegister(Func, TRI, Format, Secondary,
                                            TRI.PointerSize));
      if (TRI.PointerSize == sizeof(uint64_t))
        EXPECT_FALSE(sourceReturnReadsRegister(Func, TRI, Format,
                                               Secondary + TRI.PointerSize / 2,
                                               TRI.PointerSize / 2));
      EXPECT_FALSE(sourceReturnReadsRegister(Func, TRI, Format, Secondary, 0));
    }
}

TEST(SourceStackSpills, TemporaryRestoreChainsKeepEveryRegisterObserver) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (unsigned Mode = 0; Mode != 8; ++Mode) {
      SCOPED_TRACE(static_cast<unsigned>(Format));
      SCOPED_TRACE(Mode);
      MedFunc Func = pushedRbx(CallingConv::Win64);
      auto &Ops = Func.Blocks[0].Ops;
      Ops[4].Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
      Ops[7] = op(NdOp::COPY, temp(20), {temp(10)});
      Ops[8] = op(NdOp::STORE, none(), {sp(1), MedVar::makeConst(19, 8)});
      Ops[9] = op(NdOp::RETURN, none(), {MedVar::makeConst(19, 8)});
      if (Mode <= 1) {
        Ops.insert(Ops.begin() + 8,
                   op(NdOp::COPY, Mode ? reg(30, x86reg::R10, 1) : temp(21),
                      {temp(20)}));
      } else if (Mode <= 4) {
        // A dead temporary copy cannot hide the LOAD's physical observer.
        auto Register = Mode == 2   ? rbx(2)
                        : Mode == 3 ? reg(30, x86reg::RAX, 1)
                                    : sp(2);
        Ops[6].Output = Register;
        Ops[7].Inputs[0] = Register;
      } else if (Mode == 5) {
        Ops.back().Inputs[0] = temp(20);
      } else if (Mode == 6) {
        PhiNode Phi;
        Phi.Output = temp(21);
        Phi.Args = {{0, temp(20)}};
        Func.Blocks[0].Phis.push_back(std::move(Phi));
      } else {
        MedCallClobber Clobber;
        Clobber.Value = temp(21);
        Clobber.PreservedInput = temp(20);
        Clobber.PreservedPrefixSize = 4;
        Func.CallClobbers.push_back(Clobber);
      }
      markSourceStackAccesses(Func, Arch::X64, Format);
      EXPECT_EQ(save(Func).PrologueSave, Mode <= 1);
    }
}

TEST(SourceStackSpills, TemporaryRestoreChainsRespectTheTargetWidth) {
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      const auto &TRI = getTargetRegInfo(Architecture);
      const auto Width = TRI.PointerSize;
      auto Func = pushedRbx();
      Func.FrameSize = Width;
      auto &Ops = Func.Blocks[0].Ops;
      Ops[4].Inputs[1] = MedVar::makeUnspecified(Width, Architecture);
      Ops[7] = op(NdOp::COPY, temp(20), {temp(10)});
      Ops[8] = op(NdOp::STORE, none(), {sp(1), MedVar::makeConst(19, Width)});
      Ops[9] = op(NdOp::RETURN, none(), {MedVar::makeConst(19, Width)});
      Ops.insert(Ops.begin() + 8, op(NdOp::COPY, temp(21), {temp(20)}));
      Ops[3].Inputs[1].ConstVal = Width;
      const auto Adapt = [&](MedVar &Value) {
        Value.TheArch = Architecture;
        Value.Size = Width;
        if (Value.Kind == MedVar::Reg) {
          if (Value.Id == kSP)
            Value.RegOff = TRI.StackPointer;
          else if (Value.Id == kRBX)
            Value.RegOff = TRI.CalleeSaveRegs.front();
          else if (Value.Id == kRCX)
            Value.RegOff = TRI.IntParamRegs.front();
        }
      };
      for (auto &Operation : Ops) {
        Adapt(Operation.Output);
        for (unsigned I = 0; I < Operation.NumInputs; ++I)
          Adapt(Operation.Inputs[I]);
      }
      markSourceStackAccesses(Func, Architecture, Format);
      EXPECT_TRUE(save(Func).PrologueSave);
    }
}

TEST(SourceStackSpills, UnreadCalleeInputsRequireTheOriginalCallProof) {
  for (unsigned Mode = 0; Mode != 12; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func = pushedRbx(CallingConv::Win64);
    auto &Ops = Func.Blocks[0].Ops;
    const auto Restored = reg(30, x86reg::R10, 1);
    Ops[4].Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
    Ops[7] = op(NdOp::COPY, Restored, {temp(10)});
    Ops[8] = op(NdOp::STORE, none(), {sp(1), MedVar::makeConst(19, 8)});
    Ops[9] = op(NdOp::CALL, none(), {MedVar::makeConst(0x2000, 8)});
    Ops[9].CallSiteId = 1;
    Ops[9].Addr = 0x1010;
    Ops[9].OriginSeq = 10;
    Ops[9].CallPreservedGPRs = ~uint32_t{0};
    Func.CallUnreadRegisters.emplace(
        1, MedCallUnreadRegisters{0x2000, 0x1010, 10,
                                  uint32_t{1} << (x86reg::R10 / 8)});
    Ops.push_back(op(NdOp::RETURN, none(), {MedVar::makeConst(19, 8)}));
    if (Mode == 1)
      Func.CallUnreadRegisters.clear();
    if (Mode == 2)
      Func.CallUnreadRegisters.at(1).Families = 0;
    if (Mode == 3)
      Ops[9].Inputs[0] = MedVar::makeConst(0x3000, 8);
    if (Mode == 4)
      Ops[9].addInput(Restored);
    if (Mode == 5)
      Ops[9].Opcode = NdOp::INDIR_CALL;
    if (Mode == 6)
      ++Ops[9].Addr;
    if (Mode == 7)
      ++Ops[9].OriginSeq;
    if (Mode == 8)
      ++Ops[9].CallSiteId;
    if (Mode == 9)
      Ops.back().Inputs[0] = Restored;
    if (Mode == 10)
      Ops.insert(Ops.end() - 1,
                 op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 8)}));
    if (Mode == 11)
      Ops[9].CallPreservedGPRs = 0;
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(save(Func).PrologueSave, Mode == 0 || Mode == 11);
  }
}

TEST_P(MedPrologueSaves, AnArgumentSpillIsNoSave) {
  MedFunc Func = pushedRbx();
  Func.Blocks[0].Ops[4] = op(NdOp::STORE, none(), {sp(1), rcx(0)});
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(save(Func).PrologueSave);
}

TEST_P(MedPrologueSaves, OutOfFrameExtentsAreNotPrivateStorage) {
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF})
    for (int64_t Offset :
         {std::numeric_limits<int64_t>::max(),
          std::numeric_limits<int64_t>::max() - 7,
          std::numeric_limits<int64_t>::max() - 8,
          std::numeric_limits<int64_t>::min(), int64_t{-9}, int64_t{0}}) {
      SCOPED_TRACE(testing::Message() << unsigned(Format) << ':' << Offset);
      MedFunc Func =
          pushedRbx(Format == BinaryFormat::COFF ? CallingConv::Win64
                                                 : CallingConv::SysV_AMD64);
      Func.Blocks[0].Ops[3] =
          op(NdOp::INT_ADD, sp(1),
             {sp(0), MedVar::makeConst(uint64_t(Offset), 8)});
      markStackAccesses(Func, Arch::X64, Format);
      EXPECT_FALSE(save(Func).PrologueSave);
    }
}

/// `mov [rsp+8], rbx; …; mov rbx, [rsp+8]; ret`: MSVC saves rbx in the home
/// slot Win64 hands the callee.
MedFunc homeSlotRbx(CallingConv Convention) {
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.CC = Convention;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
               op(NdOp::COPY, rbx(0), {rbx(0)}),
               op(NdOp::COPY, rcx(0), {rcx(0)}),
               op(NdOp::INT_ADD, temp(11), {sp(0), MedVar::makeConst(8, 8)}),
               op(NdOp::STORE, none(), {temp(11), rbx(0)}),
               op(NdOp::COPY, rbx(1), {rcx(0)}),
               op(NdOp::INT_ADD, temp(12), {sp(0), MedVar::makeConst(8, 8)}),
               op(NdOp::LOAD, temp(13), {temp(12)}),
               op(NdOp::COPY, rbx(2), {temp(13)}),
               op(NdOp::RETURN, none(), {rbx(1)})};
  Func.Blocks.push_back(std::move(Block));
  return Func;
}

TEST_P(MedPrologueSaves, AWin64HomeSlotSaveIsPrologueStorage) {
  MedFunc Func = homeSlotRbx(CallingConv::Win64);
  markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
  EXPECT_TRUE(save(Func).PrologueSave);
}

TEST_P(MedPrologueSaves, OnlyWin64HandsTheCalleeHomeSlots) {
  // Above a System V callee's return address lies its caller's frame.
  MedFunc Func = homeSlotRbx(CallingConv::SysV_AMD64);
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(save(Func).PrologueSave);
}

/// `mov rax, [rsp]; ret`: the function reads the return address its call
/// pushed.
MedFunc readsReturnAddress() {
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.CC = CallingConv::SysV_AMD64;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
               op(NdOp::LOAD, temp(20), {sp(0)}),
               op(NdOp::RETURN, none(), {temp(20)})};
  Func.Blocks.push_back(std::move(Block));
  return Func;
}

const MedOp &read(const MedFunc &Func) { return Func.Blocks[0].Ops[1]; }

MedFunc neutralReturnSlot(unsigned Width = 1, int64_t Offset = 0,
                          Arch Architecture = Arch::X64) {
  auto Func = readsReturnAddress();
  const auto PointerSize = getTargetRegInfo(Architecture).PointerSize;
  auto Stack = sp(0);
  Stack.TheArch = Architecture;
  Stack.Size = PointerSize;
  auto Address = temp(21);
  Address.TheArch = Architecture;
  Address.Size = PointerSize;
  auto Old = temp(20);
  Old.TheArch = Architecture;
  Old.Size = Width;
  Func.Blocks[0].Ops = {
      op(NdOp::COPY, Stack, {Stack}),
      op(NdOp::INT_ADD, Address,
         {Stack, MedVar::makeConst(uint64_t(Offset), PointerSize)}),
      op(NdOp::ATOMIC_ADD, Old, {Address, MedVar::makeConst(0, Width)}),
      op(NdOp::RETURN, none(), {MedVar::makeConst(7, PointerSize)})};
  Func.Blocks[0].Ops[2].MemoryOrdering =
      NdMemoryOrdering::SequentiallyConsistent;
  return Func;
}

TEST(MedNeutralReturnSlot, OnlyCompleteUnobservedSlotTransactionsAreProjected) {
  for (auto Architecture : {Arch::X86, Arch::X64})
    for (auto Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (unsigned Width : {1u, 2u, 4u, 8u})
        for (int64_t Offset = -1; Offset <= 8; ++Offset) {
          SCOPED_TRACE(testing::Message()
                       << unsigned(Architecture) << '/' << unsigned(Format)
                       << '/' << Width << '/' << Offset);
          auto Func = neutralReturnSlot(Width, Offset, Architecture);
          markSourceStackAccesses(Func, Architecture, Format);
          const auto &Atomic = Func.Blocks[0].Ops[2];
          const int64_t End = getTargetRegInfo(Architecture).PointerSize;
          const bool Fits =
              Offset >= 0 && Offset < End && Width <= End - Offset;
          EXPECT_EQ(Atomic.SourceReturnSlotOffset.has_value(), Fits);
          if (Fits && Atomic.SourceReturnSlotOffset)
            EXPECT_EQ(*Atomic.SourceReturnSlotOffset, Offset);
          EXPECT_EQ(Atomic.Opcode, NdOp::ATOMIC_ADD);
          EXPECT_FALSE(Atomic.PrologueSave);
          EXPECT_EQ(Func.Blocks[0].Ops.size(), 4u);
        }
}

TEST(MedNeutralReturnSlot, ChangedBodiesCannotRetainTheAddressProof) {
  for (unsigned Case = 0; Case < 14; ++Case) {
    SCOPED_TRACE(Case);
    auto Func = neutralReturnSlot();
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    ASSERT_EQ(Func.Blocks[0].Ops[2].SourceReturnSlotOffset, 0);
    auto &Ops = Func.Blocks[0].Ops;
    auto &Atomic = Ops[2];
    auto Entry = StackEntryKind::Call;
    switch (Case) {
    case 0:
      Atomic.Inputs[1].ConstVal = 1;
      break;
    case 1:
      Atomic.Opcode = NdOp::ATOMIC_XCHG;
      break;
    case 2:
      Atomic.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      break;
    case 3:
      Atomic.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
      break;
    case 4:
      Atomic.MemoryOrdering = NdMemoryOrdering::Relaxed;
      break;
    case 5:
      Atomic.Inputs[0].Size = 4;
      break;
    case 6:
      Atomic.Inputs[1].Size = 2;
      break;
    case 7:
      Ops[3].Inputs[0] = Atomic.Output;
      break;
    case 8:
      Ops[1].Inputs[0] = rcx(0);
      break;
    case 9:
      Entry = StackEntryKind::ProcessEntry;
      break;
    case 10:
      Func.Blocks[0].Preds.push_back(0);
      break;
    case 11:
      Func.SkippedSSA = true;
      break;
    case 12:
      Ops[1].Inputs[1].ConstVal = 8;
      break;
    case 13:
      Func.AnalystStackFrame = true;
      break;
    }
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF, Entry);
    EXPECT_FALSE(Atomic.SourceReturnSlotOffset);
    EXPECT_FALSE(Atomic.PrologueSave);
  }
}

TEST(MedNeutralReturnSlot, FlagAndPhiReadersKeepOriginalReturnSlotBytes) {
  for (bool PhiRead : {false, true}) {
    auto Func = neutralReturnSlot();
    auto &Block = Func.Blocks[0];
    const auto Old = Block.Ops[2].Output;
    if (PhiRead) {
      PhiNode Phi;
      Phi.Output = temp(22);
      Phi.Args.emplace_back(0, Old);
      Block.Phis.push_back(std::move(Phi));
    } else {
      Block.Ops.insert(
          Block.Ops.end() - 1,
          op(NdOp::INT_EQUAL, temp(22), {Old, MedVar::makeConst(0, Old.Size)}));
      Block.Ops.back().Inputs[0] = temp(22);
    }
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    EXPECT_FALSE(Block.Ops[2].SourceReturnSlotOffset);
  }
}

TEST(MedNeutralReturnSlot, AnotherEntryDoesNotInheritTheCallersSlot) {
  auto Func = neutralReturnSlot();
  MedBlock Other;
  Other.Id = 1;
  Other.StartAddr = Func.Entry + 16;
  Other.Ops = {Func.Blocks[0].Ops[2], Func.Blocks[0].Ops.back()};
  Other.Ops.front().Output.Id = 30;
  Func.Blocks.push_back(std::move(Other));
  markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
  EXPECT_FALSE(Func.Blocks[0].Ops[2].SourceReturnSlotOffset);
  EXPECT_FALSE(Func.Blocks[1].Ops[0].SourceReturnSlotOffset);
}

TEST_P(MedPrologueSaves, ALoadOfTheEntrySlotIsTheReturnAddress) {
  MedFunc Func = readsReturnAddress();
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_TRUE(read(Func).ReturnAddressRead);
}

TEST_P(MedPrologueSaves, AFunctionThatWritesTheSlotReadsItsOwnValue) {
  MedFunc Func = readsReturnAddress();
  auto &Ops = Func.Blocks[0].Ops;
  Ops.insert(Ops.begin() + 1, op(NdOp::STORE, none(), {sp(0), rcx(0)}));
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(Func.Blocks[0].Ops[2].ReturnAddressRead);
}

TEST_P(MedPrologueSaves, ANarrowLoadOfTheEntrySlotIsNoReturnAddress) {
  MedFunc Func = readsReturnAddress();
  MedVar Narrow = temp(20);
  Narrow.Size = 4;
  Func.Blocks[0].Ops[1].Output = Narrow;
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(read(Func).ReturnAddressRead);
}

TEST_P(MedPrologueSaves, AProcessEntryHasNoReturnAddress) {
  // The kernel starts `_start` with argc at the stack pointer.
  MedFunc Func = readsReturnAddress();
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF,
                    StackEntryKind::ProcessEntry);
  EXPECT_FALSE(read(Func).ReturnAddressRead);
}

TEST_P(MedPrologueSaves, AArch64KeepsItsReturnAddressInTheLinkRegister) {
  MedFunc Func = readsReturnAddress();
  markStackAccesses(Func, Arch::AArch64, BinaryFormat::ELF);
  EXPECT_FALSE(read(Func).ReturnAddressRead);
}

/// A function that keeps its frame record, the caller's frame pointer and
/// its own return address, below its entry stack pointer and calls another:
/// `stp x29, x30, [sp, #-16]!; mov x29, sp; bl f; ldp x29, x30, [sp], #16;
/// ret`, or `sd ra, 8(sp); sd s0, 0(sp); addi s0, sp, 16` and the same on
/// RISC-V.
struct FrameRecord {
  explicit FrameRecord(Arch TheArch)
      : TheArch(TheArch), TRI(getTargetRegInfo(TheArch)) {
    Func.Entry = 0x1000;
    Func.FrameSize = 16;
    MedBlock &Block = Func.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = Func.Entry;
    const MedVar Beside = value(10), Slot = value(12), Reloaded = value(13);
    Block.Ops = {
        op(NdOp::COPY, stack(0), {stack(0)}),
        op(NdOp::COPY, frame(0), {frame(0)}),
        op(NdOp::COPY, link(0), {link(0)}),
        op(NdOp::INT_SUB, stack(1), {stack(0), MedVar::makeConst(16, 8)}),
        op(NdOp::STORE, none(), {stack(1), frame(0)}),
        op(NdOp::INT_ADD, Beside, {stack(1), MedVar::makeConst(8, 8)}),
        op(NdOp::STORE, none(), {Beside, link(0)}),
        op(NdOp::INT_ADD, frame(1),
           {stack(1), MedVar::makeConst(isRISCV(TheArch) ? 16 : 0, 8)}),
        op(NdOp::CALL, result(1), {MedVar::makeConst(0x2000, 8)}),
        op(NdOp::LOAD, value(11), {stack(1)}),
        op(NdOp::COPY, frame(2), {value(11)}),
        op(NdOp::INT_ADD, Slot, {stack(1), MedVar::makeConst(8, 8)}),
        op(NdOp::LOAD, Reloaded, {Slot}),
        op(NdOp::COPY, link(2), {Reloaded}),
        op(NdOp::INT_ADD, stack(2), {stack(1), MedVar::makeConst(16, 8)})};
    MedVar Target = link(2);
    if (isRISCV(TheArch)) {
      add(op(NdOp::INT_ADD, value(14), {Target, MedVar::makeConst(0, 8)}));
      add(op(NdOp::INT_AND, value(15),
             {value(14), MedVar::makeConst(~uint64_t{1}, 8)}));
      Target = value(15);
    }
    add(op(NdOp::RETURN, none(), {Target}));
  }

  MedVar held(int Id, uint64_t RegOff, int Version) const {
    MedVar V = reg(Id, RegOff, Version);
    V.TheArch = TheArch;
    return V;
  }
  MedVar stack(int Version) const { return held(1, TRI.StackPointer, Version); }
  MedVar frame(int Version) const { return held(2, TRI.FramePointer, Version); }
  MedVar link(int Version) const { return held(3, TRI.LinkRegister, Version); }
  MedVar result(int Version) const {
    return held(4, TRI.IntReturnReg, Version);
  }
  MedVar value(int Id) const {
    MedVar V = temp(Id);
    V.TheArch = TheArch;
    return V;
  }
  void add(MedOp Op) { Func.Blocks[0].Ops.push_back(std::move(Op)); }
  void beforeReturn(MedOp Op) {
    auto &Ops = Func.Blocks[0].Ops;
    Ops.insert(Ops.end() - 1, std::move(Op));
  }
  /// Hands \p Address to the call.
  void pass(const MedVar &Address) {
    MedOp &Call = Func.Blocks[0].Ops[8];
    Call.addInput(Address);
    Call.CalleeRegisterArgs = 1;
    MedCallInfo &Info = Func.CallInfos.emplace_back();
    Info.BlockId = 0;
    Info.OpIdx = 8;
    Info.TargetAddr = 0x2000;
    Info.Args = {Address};
  }
  const MedOp &savedFrame() const { return Func.Blocks[0].Ops[4]; }
  const MedOp &savedLink() const { return Func.Blocks[0].Ops[6]; }

  Arch TheArch;
  const TargetRegInfo &TRI;
  MedFunc Func;
};

TEST_P(MedPrologueSaves, AReturnAddressSavedForTheReturnIsNoObject) {
  for (Arch TheArch : {Arch::AArch64, Arch::RISCV64}) {
    SCOPED_TRACE(static_cast<int>(TheArch));
    FrameRecord F(TheArch);
    markStackAccesses(F.Func, TheArch, BinaryFormat::ELF);
    EXPECT_TRUE(F.savedFrame().PrologueSave);
    EXPECT_TRUE(F.savedLink().PrologueSave);
  }
}

TEST_P(MedPrologueSaves, AReturnAddressTheFunctionReadsAgainStays) {
  for (Arch TheArch : {Arch::AArch64, Arch::RISCV64}) {
    SCOPED_TRACE(static_cast<int>(TheArch));
    // `return __builtin_return_address(0);` behind the call.
    FrameRecord Returned(TheArch);
    Returned.beforeReturn(
        op(NdOp::COPY, Returned.result(2), {Returned.value(13)}));
    markStackAccesses(Returned.Func, TheArch, BinaryFormat::ELF);
    EXPECT_FALSE(Returned.savedLink().PrologueSave);
    EXPECT_TRUE(Returned.savedFrame().PrologueSave);
    // The function only stores it somewhere.
    FrameRecord Stored(TheArch);
    Stored.beforeReturn(op(NdOp::STORE, none(),
                           {MedVar::makeConst(0x4000, 8), Stored.value(13)}));
    markStackAccesses(Stored.Func, TheArch, BinaryFormat::ELF);
    EXPECT_FALSE(Stored.savedLink().PrologueSave);
    // Nor does arithmetic leave it an address of code.
    for (const auto &[Opcode, Number] :
         {std::pair{NdOp::INT_ADD, uint64_t{4}},
          std::pair{NdOp::INT_AND, ~uint64_t{15}}}) {
      FrameRecord Changed(TheArch);
      Changed.Func.Blocks[0].Ops.back().Inputs[0] = Changed.value(20);
      Changed.beforeReturn(op(Opcode, Changed.value(20),
                              {Changed.link(2), MedVar::makeConst(Number, 8)}));
      markStackAccesses(Changed.Func, TheArch, BinaryFormat::ELF);
      EXPECT_FALSE(Changed.savedLink().PrologueSave);
    }
    // `return __builtin_frame_address(1);`
    FrameRecord Caller(TheArch);
    Caller.beforeReturn(op(NdOp::COPY, Caller.result(2), {Caller.value(11)}));
    markStackAccesses(Caller.Func, TheArch, BinaryFormat::ELF);
    EXPECT_FALSE(Caller.savedFrame().PrologueSave);
    EXPECT_TRUE(Caller.savedLink().PrologueSave);
  }
  // The return of an x86 function names the result.
  MedFunc Func = pushedRbx();
  for (MedOp &Op : Func.Blocks[0].Ops) {
    const auto Rename = [](MedVar &V) {
      if (V.Kind == MedVar::Reg && V.RegOff == reg::RBX)
        V.RegOff = reg::RBP;
    };
    Rename(Op.Output);
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      Rename(Op.Inputs[I]);
  }
  MedFunc Returning = Func;
  Returning.Blocks[0].Ops.back().Inputs[0] = temp(10);
  markStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
  EXPECT_TRUE(save(Func).PrologueSave);
  markStackAccesses(Returning, Arch::X64, BinaryFormat::ELF);
  EXPECT_FALSE(save(Returning).PrologueSave);
}

TEST_P(MedPrologueSaves, AnUnwinderReadsTheFrameRecordItIsHanded) {
  for (Arch TheArch : {Arch::AArch64, Arch::RISCV64}) {
    SCOPED_TRACE(static_cast<int>(TheArch));
    FrameRecord F(TheArch);
    F.pass(F.frame(1));
    markStackAccesses(F.Func, TheArch, BinaryFormat::ELF);
    EXPECT_FALSE(F.savedFrame().PrologueSave);
    EXPECT_FALSE(F.savedLink().PrologueSave);
    // AArch64's frame pointer leads to the first of the two words, and RISC-V's
    // past the second: no other address tells of both.
    const bool Behind = TheArch == Arch::RISCV64;
    FrameRecord Second(TheArch);
    Second.pass(Second.value(10));
    markStackAccesses(Second.Func, TheArch, BinaryFormat::ELF);
    EXPECT_EQ(Second.savedFrame().PrologueSave, !Behind);
    EXPECT_FALSE(Second.savedLink().PrologueSave);
    FrameRecord Past(TheArch);
    Past.pass(Past.stack(0));
    markStackAccesses(Past.Func, TheArch, BinaryFormat::ELF);
    EXPECT_EQ(Past.savedFrame().PrologueSave, !Behind);
    EXPECT_EQ(Past.savedLink().PrologueSave, !Behind);
  }
}

void consumeFrameRead(MedBlock &Block) {
  MedOp Call = op(NdOp::CALL, temp(20), {MedVar::makeConst(0x2000, 8)});
  auto Signature = std::make_shared<FixedIntegerCallArguments>();
  const auto Registers =
      getTargetRegInfo(Arch::X64).integerArgumentLayout(true);
  for (auto Register : Registers.Registers) {
    Signature->Parameters.push_back(
        {SourceABICarrierKind::IntegerRegister, Register, 0, 8});
    Call.addInput(MedVar::makeConst(0, 8));
  }
  Signature->Parameters.push_back({SourceABICarrierKind::Stack, 0, 40, 8});
  Call.addInput(temp(10));
  Call.IntegerCallSignature = std::move(Signature);
  Block.Ops.insert(Block.Ops.end() - 1, std::move(Call));
}

TEST(SourceFrameReads, MissingAndPartialPrivateBytesRemainUnavailable) {
  for (unsigned WrittenBytes : {0, 4, 8}) {
    SCOPED_TRACE(WrittenBytes);
    auto Func = pushedRbx();
    auto &Store = Func.Blocks[0].Ops[4];
    if (WrittenBytes)
      Store.Inputs[1].Size = WrittenBytes;
    else
      Store = op(NdOp::NOP, none(), {});
    consumeFrameRead(Func.Blocks.back());
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    const auto &Read = Func.Blocks[0].Ops[6];
    if (WrittenBytes == 8)
      EXPECT_EQ(Read.Opcode, NdOp::LOAD);
    else {
      ASSERT_EQ(Read.Opcode, NdOp::COPY);
      ASSERT_EQ(Read.NumInputs, 1);
      EXPECT_EQ(Read.Inputs[0].Kind, MedVar::Unspecified);
      EXPECT_EQ(Read.Inputs[0].Size, 8);
    }
  }
}

TEST(SourceFrameReads, PossibleWritersPreventAnUnavailableClaim) {
  for (auto Barrier :
       {NdOp::CALL, NdOp::INDIR_CALL, NdOp::INTRINSIC, NdOp::ATOMIC_XCHG,
        NdOp::ATOMIC_ADD, NdOp::ATOMIC_CMPXCHG, NdOp::STORE}) {
    SCOPED_TRACE(ndOpName(Barrier));
    auto Func = pushedRbx();
    Func.Blocks[0].Ops[4] =
        op(Barrier, none(), {rcx(0), MedVar::makeConst(0, 8)});
    consumeFrameRead(Func.Blocks.back());
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(Func.Blocks[0].Ops[6].Opcode, NdOp::LOAD);
  }
}

TEST(SourceFrameReads, AllPredecessorWritesAndQueryBackedgesAreConsidered) {
  for (unsigned Shape : {0, 1, 2, 3}) {
    SCOPED_TRACE(Shape);
    auto Func = pushedRbx();
    auto &Entry = Func.Blocks[0];
    MedBlock Query;
    Query.Id = 3;
    Query.Ops.assign(Entry.Ops.begin() + 6, Entry.Ops.end());
    Query.Preds = {1, 2};
    Entry.Ops.resize(4);
    Entry.Succs = {1, 2};
    MedBlock Left, Right;
    Left.Id = 1;
    Right.Id = 2;
    Left.Preds = Right.Preds = {0};
    Left.Succs = Right.Succs = {3};
    if (Shape == 1)
      Left.Ops.push_back(op(NdOp::STORE, none(), {sp(1), rbx(0)}));
    if (Shape == 2) {
      Query.Preds.push_back(3);
      Query.Succs = {3};
    }
    if (Shape == 3) // A stale/incomplete edge cannot establish an entry path.
      Query.Preds.clear();
    Func.Blocks.push_back(std::move(Left));
    Func.Blocks.push_back(std::move(Right));
    Func.Blocks.push_back(std::move(Query));
    consumeFrameRead(Func.Blocks.back());
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(Func.Blocks.back().Ops[0].Opcode,
              Shape ? NdOp::LOAD : NdOp::COPY);
  }
}

TEST(SourceFrameReads, GeneralPartialLoadsKeepTheirInitializedBits) {
  auto Func = pushedRbx();
  Func.Blocks[0].Ops[4].Inputs[1].Size = 4;
  // Only the low written word is returned. A source-only proof must not
  // replace the whole load with unavailable state merely for its upper word.
  auto LowWord =
      op(NdOp::SUBBYTES, temp(30), {temp(10), MedVar::makeConst(0, 4)});
  LowWord.Output.Size = 4;
  Func.Blocks[0].Ops.back().Inputs[0] = LowWord.Output;
  Func.Blocks[0].Ops.insert(Func.Blocks[0].Ops.end() - 1, LowWord);
  markSourceStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
  EXPECT_EQ(Func.Blocks[0].Ops[6].Opcode, NdOp::LOAD);
}

TEST(SourceStackSpills, NontrappingBitCountsDoNotObserveScratchBytes) {
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func = pushedRbx();
    auto &Ops = Func.Blocks[0].Ops;
    Ops.resize(5);
    Ops[4].Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
    if (Mode == 2)
      Ops.push_back(op(NdOp::LOAD, temp(20), {sp(1)}));
    Ops.push_back(op(Mode == 1 ? NdOp::INT_DIV : NdOp::POPCOUNT, temp(21),
                     {Mode == 2 ? temp(20) : rcx(0)}));
    if (Mode == 1)
      Ops.back().addInput(MedVar::makeConst(0, 8));
    Ops.push_back(op(NdOp::STORE, none(), {sp(1), MedVar::makeConst(19, 8)}));
    Ops.push_back(op(NdOp::RETURN, none(), {temp(21)}));
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
    EXPECT_EQ(save(Func).PrologueSave, Mode == 0);
    EXPECT_FALSE(Ops[Ops.size() - 3].Dead);
  }
}

TEST(SourceStackSpills, ImplicitCallWritesAreNotProjectedFrameStores) {
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    MedFunc Func = pushedRbx();
    auto &Ops = Func.Blocks[0].Ops;
    Ops.resize(5);
    Ops[4].Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
    Ops.push_back(op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(8, 8)}));
    Ops.push_back(op(NdOp::CALL, temp(20), {MedVar::makeConst(0x2000, 8)}));
    if (Mode == 2)
      Ops.back().addInput(sp(1));
    if (Mode == 0)
      Ops.push_back(op(NdOp::LOAD, temp(21), {sp(1)}));
    Ops.push_back(op(NdOp::RETURN, none(),
                     {Mode == 0   ? temp(21)
                      : Mode == 1 ? sp(1)
                                  : MedVar::makeConst(19, 8)}));
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::ELF);
    // CALL replaced the old bytes in the machine, but the C frame has no
    // corresponding store. A later load, returned frame address or callee
    // observation must not turn an unavailable value into uninitialized C.
    EXPECT_FALSE(save(Func).PrologueSave);
  }
}

BinaryImage callSlotImage(uint8_t Encoding = 0xe8) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Segment Code;
  Code.VA = 0x1000;
  Code.Size = 64;
  Code.Data.resize(Code.Size, 0x90);
  Code.Data[8] = Encoding;
  Image.Segments.push_back(std::move(Code));
  return Image;
}

MedFunc observedCallSlot() {
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "call_slot";
  Func.FrameSize = 40;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Func.Entry;
  Block.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
               op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(32, 8)}),
               op(NdOp::INT_SUB, temp(20), {sp(1), MedVar::makeConst(8, 8)}),
               op(NdOp::STORE, none(), {temp(20), MedVar::makeConst(19, 8)}),
               op(NdOp::CALL, temp(21), {MedVar::makeConst(0x2000, 8)}),
               op(NdOp::LOAD, temp(22), {temp(20)}),
               op(NdOp::RETURN, none(), {temp(22)})};
  Block.Ops[4].Addr = 0x1008;
  Block.Ops[5].Addr = 0x100d;
  Func.Blocks.push_back(std::move(Block));
  return Func;
}

TEST(SourceCallReturnReads, PhysicalPushOverwritesAnUnavailablePrivateSpill) {
  for (Arch Architecture : {Arch::X86, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(static_cast<unsigned>(Format));
      auto Func = observedCallSlot();
      auto Image = callSlotImage();
      Image.Arch = Architecture;
      Image.Format = Format;
      Image.Bits =
          Architecture == Arch::X86 ? Bitness::Bits32 : Bitness::Bits64;
      const auto Width = getTargetRegInfo(Architecture).PointerSize;
      auto &Ops = Func.Blocks[0].Ops;
      Ops.erase(Ops.begin() + 5);
      Ops.back().Inputs[0] = MedVar::makeConst(7, Width);
      Ops[3].Inputs[1] = MedVar::makeUnspecified(Width, Architecture);
      Ops[2].Inputs[1].ConstVal = Width;
      for (auto &Op : Ops) {
        Op.Output.TheArch = Architecture;
        Op.Output.Size = Width;
        for (unsigned I = 0; I < Op.NumInputs; ++I) {
          Op.Inputs[I].TheArch = Architecture;
          Op.Inputs[I].Size = Width;
        }
      }
      std::string Error;
      ASSERT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
      ASSERT_EQ(Ops.size(), 8u);
      EXPECT_EQ(Ops[5].Opcode, NdOp::STORE);
      EXPECT_EQ(Ops[5].Inputs[1].ConstVal, 0x100du);
      markSourceStackAccesses(Func, Architecture, Format, StackEntryKind::Call,
                              &Image);
      EXPECT_TRUE(Ops[3].PrologueSave);
      EXPECT_FALSE(Ops[5].PrologueSave);
      EXPECT_TRUE(validateSourceCallReturnReads(Func, Image, Error)) << Error;
    }
}

TEST(SourceCallReturnReads, EarlyCallDoesNotOverwriteAFutureSpill) {
  for (bool ReadPC : {false, true}) {
    auto Func = observedCallSlot();
    auto Image = callSlotImage();
    Image.Bits = Bitness::Bits64;
    auto &Ops = Func.Blocks.front().Ops;
    Ops[3].Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
    // call; [read PC;] store incoming state to the same slot; return
    std::rotate(Ops.begin() + 3, Ops.begin() + 4, Ops.begin() + 6);
    if (!ReadPC) {
      Ops.erase(Ops.begin() + 4);
      Ops.back().Inputs[0] = MedVar::makeConst(7, 8);
    }
    std::string Error;
    ASSERT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
    ASSERT_EQ(Ops.size(), ReadPC ? 9u : 6u);
    if (ReadPC) {
      EXPECT_EQ(Ops[4].Opcode, NdOp::STORE);
      EXPECT_EQ(Ops[4].Inputs[1].ConstVal, 0x100du);
    }
    EXPECT_EQ(Ops[ReadPC ? 5 : 3].Opcode, NdOp::CALL);
    EXPECT_TRUE(validateSourceCallReturnReads(Func, Image, Error)) << Error;
  }
}

TEST(SourceCallReturnReads, AReadBeforeThePhysicalPushStillObservesTheSpill) {
  auto Func = observedCallSlot();
  auto Image = callSlotImage();
  Image.Bits = Bitness::Bits64;
  auto &Ops = Func.Blocks[0].Ops;
  Ops[3].Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
  std::swap(Ops[4], Ops[5]);
  std::string Error;
  ASSERT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
  EXPECT_EQ(Ops.size(), 9u);
  markSourceStackAccesses(Func, Arch::X64, BinaryFormat::ELF,
                          StackEntryKind::Call, &Image);
  EXPECT_FALSE(Ops[3].PrologueSave);
  EXPECT_EQ(Ops[4].Opcode, NdOp::LOAD);
}

TEST(SourceCallReturnReads, ScratchProjectionNeedsAnExactCallAndPrivateFrame) {
  for (unsigned Mode = 0; Mode < 8; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Func = observedCallSlot();
    auto Image = callSlotImage();
    Image.Bits = Bitness::Bits64;
    auto &Ops = Func.Blocks[0].Ops;
    Ops.erase(Ops.begin() + 5);
    Ops[3].Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
    Ops.back().Inputs[0] = MedVar::makeConst(7, 8);
    switch (Mode) {
    case 0:
      Image.Segments[0].Data[8] = 0xe9; // Synthetic tail, no physical push.
      break;
    case 1:
      Image.Segments[0].Data.resize(10); // Truncated near CALL.
      Image.Segments[0].Size = 10;
      break;
    case 2:
      Func.FrameSize = 32;
      break;
    case 3:
      Func.AnalystStackFrame = true;
      break;
    case 4:
      Func.SkippedSSA = true;
      break;
    case 5:
      Ops.insert(Ops.begin() + 4, op(NdOp::COPY, sp(2),
                                     {MedVar::makeUnspecified(8, Arch::X64)}));
      break;
    case 6:
      Func.Blocks[0].Preds = {4};
      break;
    case 7:
      Func.EntryKind = StackEntryKind::ProcessEntry;
      break;
    }
    const auto Count = Ops.size();
    std::string Error;
    EXPECT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
    EXPECT_EQ(Ops.size(), Count);
    EXPECT_FALSE(Ops[3].PrologueSave);
    EXPECT_EQ(Ops[3].Inputs[1].Kind, MedVar::Unspecified);
  }
}

TEST(SourceCallReturnReads, IndirectTargetRolesSurviveThePhysicalPush) {
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Func = observedCallSlot();
    auto Image = callSlotImage();
    Image.Bits = Bitness::Bits64;
    auto &Bytes = Image.Segments[0].Data;
    auto &Ops = Func.Blocks[0].Ops;
    Bytes[8] = 0xff;
    MedVar Target = rcx(0);
    va_t PC = 0x100a;
    if (Mode == 0) {
      // A literal INDIR_CALL operand is pointer storage, such as an IAT slot.
      Bytes[9] = 0x15;
      Target = MedVar::makeConst(0x3000, 8);
      PC = 0x100e;
    } else if (Mode == 1) {
      Bytes[9] = 0xd1; // call rcx: a variable is the callable value.
    } else {
      // call [rsp - 8] already loads its target before the implicit push.
      Bytes[9] = 0x54;
      Bytes[10] = 0x24;
      Bytes[11] = 0xf8;
      Target = temp(23);
      PC = 0x100c;
    }
    Ops[4].Opcode = NdOp::INDIR_CALL;
    Ops[4].Inputs[0] = Target;
    if (Mode == 2)
      Ops.insert(Ops.begin() + 4, op(NdOp::LOAD, Target, {Ops[2].Output}));
    const size_t Store = Mode == 2 ? 6 : 5;
    std::string Error;
    ASSERT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
    ASSERT_EQ(Ops.size(), Mode == 2 ? 10u : 9u);
    if (Mode == 2) {
      EXPECT_EQ(Ops[4].Opcode, NdOp::LOAD);
      EXPECT_EQ(Ops[4].Inputs[0], Ops[2].Output);
      EXPECT_EQ(Ops[4].Output, Target);
    }
    EXPECT_EQ(Ops[Store].Opcode, NdOp::STORE);
    EXPECT_EQ(Ops[Store].Inputs[1].ConstVal, PC);
    EXPECT_EQ(Ops[Store + 1].Opcode, NdOp::INDIR_CALL);
    EXPECT_EQ(Ops[Store + 1].Inputs[0], Target);
    EXPECT_TRUE(validateSourceCallReturnReads(Func, Image, Error)) << Error;
  }
}

TEST(SourceCallReturnReads, ConstantOldContentsCannotHideTheImplicitWrite) {
  for (Arch Architecture : {Arch::X64, Arch::X86}) {
    SCOPED_TRACE(static_cast<unsigned>(Architecture));
    auto Func = observedCallSlot();
    auto Image = callSlotImage();
    Image.Arch = Architecture;
    const auto Width = getTargetRegInfo(Architecture).PointerSize;
    for (auto &Op : Func.Blocks[0].Ops) {
      Op.Output.TheArch = Architecture;
      Op.Output.Size = Width;
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        Op.Inputs[I].TheArch = Architecture;
        Op.Inputs[I].Size = Width;
      }
    }
    Func.Blocks[0].Ops[2].Inputs[1].ConstVal = Width;
    std::string Error;
    EXPECT_FALSE(validateSourceCallReturnReads(Func, Image, Error));
    EXPECT_NE(Error.find("physical CALL return slot"), std::string::npos);
    EXPECT_NE(Error.find("100D"), std::string::npos);
    EXPECT_EQ(Func.Blocks[0].Ops[3].Inputs[1].ConstVal, 19u);
    EXPECT_FALSE(Func.Blocks[0].Ops[3].PrologueSave);
  }
}

TEST(SourceCallReturnReads, MaterializesTheOriginalPCAndRevalidatesTheStore) {
  auto Func = observedCallSlot();
  auto Image = callSlotImage();
  Image.Bits = Bitness::Bits64;
  std::string Error;
  ASSERT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
  ASSERT_EQ(Func.Blocks[0].Ops.size(), 9u);
  const auto &Write = Func.Blocks[0].Ops[5];
  EXPECT_EQ(Write.Opcode, NdOp::STORE);
  EXPECT_EQ(Write.Inputs[1].ConstVal, 0x100du);
  EXPECT_EQ(Write.Inputs[1].Size, 8u);
  EXPECT_FALSE(Write.PrologueSave);
  EXPECT_TRUE(validateSourceCallReturnReads(Func, Image, Error)) << Error;
  ASSERT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
  EXPECT_EQ(Func.Blocks[0].Ops.size(), 9u);
  Func.Blocks[0].Ops[5].Inputs[1].ConstVal ^= 1;
  EXPECT_FALSE(validateSourceCallReturnReads(Func, Image, Error));
  Func.Blocks[0].Ops[5].Inputs[1].ConstVal ^= 1;
  // A changed call length cannot reuse a saved return-PC assertion.
  Image.Segments[0].Data[8] = 0xff;
  Image.Segments[0].Data[9] = 0xd0; // call rax: next PC is 0x100a
  EXPECT_FALSE(validateSourceCallReturnReads(Func, Image, Error));
}

TEST(SourceCallReturnReads, MaterializationRetainsPartialOutputAndFrameExtent) {
  auto Func = observedCallSlot();
  Func.FrameSize = 32;
  auto &Ops = Func.Blocks[0].Ops;
  Ops.insert(Ops.begin() + 5,
             op(NdOp::STORE, none(), {temp(20), MedVar::makeConst(29, 4)}));
  auto Image = callSlotImage();
  Image.Bits = Bitness::Bits64;
  std::string Error;
  ASSERT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
  EXPECT_EQ(Func.FrameSize, 40);
  EXPECT_EQ(Func.Blocks[0].Ops[5].Inputs[1].ConstVal, 0x100du);
  EXPECT_EQ(Func.Blocks[0].Ops[7].Inputs[1].ConstVal, 29u);
  EXPECT_EQ(Func.Blocks[0].Ops[7].Inputs[1].Size, 4u);
  EXPECT_TRUE(validateSourceCallReturnReads(Func, Image, Error)) << Error;
}

TEST(SourceCallReturnReads, MaterializationNeverTurnsTailsIntoPushes) {
  auto Func = observedCallSlot();
  auto Image = callSlotImage(0xe9);
  Image.Bits = Bitness::Bits64;
  std::string Error;
  EXPECT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
  EXPECT_EQ(Func.Blocks[0].Ops.size(), 7u);
}

TEST(SourceCallReturnReads, MaterializesDynamicLocalFrameCallReturnWrite) {
  // A function with a dynamic/branching local stack allocation (e.g. MSVC CRT
  // stack realignment or conditional sub rsp) has no single constant entry
  // stack offset at the CALL, but its stack pointer is proven <= entry RSP.
  // Materialize the CALL's return-address store instead of refusing the whole
  // function.
  auto Func = observedCallSlot();
  // Keep the local slot at fixed offset sp(1) - 8 (e.g. via frame pointer),
  // and dynamically realign RSP right before CALL: sp(3) = sp(1) & -16
  // (proven <= -32 <= 0, non-constant offset).
  auto &Ops = Func.Blocks[0].Ops;
  // Place the fixed-offset local slot at sp(1) - 16 ([-48, -40)) and subtract
  // a runtime-bounded non-negative local allocation (arg0 & 0x30) from RSP
  // before CALL so entryStackOffsets is unknown while the upper bound is -32.
  MedVar Arg0;
  Arg0.Kind = MedVar::Param;
  Arg0.Id = 0;
  Arg0.Size = 8;
  Arg0.TheArch = Arch::X64;
  Ops[2].Inputs[1] = MedVar::makeConst(16, 8);
  Ops.insert(Ops.begin() + 4,
             op(NdOp::INT_AND, temp(30), {Arg0, MedVar::makeConst(0x30, 8)}));
  Ops.insert(Ops.begin() + 5, op(NdOp::INT_SUB, sp(3), {sp(1), temp(30)}));
  auto Image = callSlotImage();
  Image.Bits = Bitness::Bits64;
  std::string Error;
  ASSERT_TRUE(preserveSourceCallReturnWrites(Func, Image, Error)) << Error;
  EXPECT_GE(Func.FrameSize, 40);
  EXPECT_GE(Func.FrameHeadroom, 8);
  EXPECT_TRUE(validateSourceCallReturnReads(Func, Image, Error)) << Error;
}

TEST(SourceCallReturnReads, MaterializationIsTransactionalForUnknownStacks) {
  for (bool MissingStack : {false, true}) {
    auto Func = observedCallSlot();
    if (MissingStack)
      Func.Blocks[0].Ops.insert(
          Func.Blocks[0].Ops.begin() + 4,
          op(NdOp::COPY, sp(2), {MedVar::makeUnspecified(8, Arch::X64)}));
    const auto Before = Func.Blocks[0].Ops.size();
    auto Image = callSlotImage();
    Image.Bits = Bitness::Bits64;
    std::string Error;
    EXPECT_FALSE(preserveSourceCallReturnWrites(Func, Image, Error,
                                                MissingStack ? 262144 : 0));
    EXPECT_EQ(Func.Blocks[0].Ops.size(), Before);
    EXPECT_EQ(Func.Blocks[0].Ops[3].Inputs[1].ConstVal, 19u);
  }
}

TEST(SourceCallReturnReads, MaterializationRequiresAnActualCompleteNearCall) {
  for (unsigned Size : {9u, 10u, 11u, 12u}) {
    auto Func = observedCallSlot();
    auto Image = callSlotImage();
    Image.Bits = Bitness::Bits64;
    Image.Segments[0].Size = Size;
    Image.Segments[0].Data.resize(Size);
    std::string Error;
    EXPECT_FALSE(preserveSourceCallReturnWrites(Func, Image, Error));
    EXPECT_EQ(Func.Blocks[0].Ops.size(), 7u);
  }
}

TEST(SourceCallReturnReads, OnlyLaterWritesOfEachObservedByteEndTheHazard) {
  for (unsigned Bytes : {1u, 4u, 8u}) {
    auto Func = observedCallSlot();
    auto &Ops = Func.Blocks[0].Ops;
    Ops.insert(Ops.begin() + 5, op(NdOp::STORE, none(),
                                   {temp(20), MedVar::makeConst(29, Bytes)}));
    std::string Error;
    EXPECT_EQ(validateSourceCallReturnReads(Func, callSlotImage(), Error),
              Bytes == 8)
        << Error;
    Ops[6].Output.Size = Bytes;
    EXPECT_TRUE(validateSourceCallReturnReads(Func, callSlotImage(), Error))
        << Error;
  }
  auto Func = observedCallSlot();
  auto &Ops = Func.Blocks[0].Ops;
  Ops.insert(Ops.begin() + 5,
             {op(NdOp::STORE, none(), {temp(20), MedVar::makeConst(29, 4)}),
              op(NdOp::INT_ADD, temp(23), {temp(20), MedVar::makeConst(4, 8)}),
              op(NdOp::STORE, none(), {temp(23), MedVar::makeConst(31, 4)})});
  std::string Error;
  EXPECT_TRUE(validateSourceCallReturnReads(Func, callSlotImage(), Error))
      << Error;
}

TEST(SourceCallReturnReads, EarlierReadsAndSeparatedSlotsStayValid) {
  auto Func = observedCallSlot();
  std::swap(Func.Blocks[0].Ops[4], Func.Blocks[0].Ops[5]);
  std::string Error;
  EXPECT_TRUE(validateSourceCallReturnReads(Func, callSlotImage(), Error))
      << Error;
  Func = observedCallSlot();
  Func.Blocks[0].Ops[2].Inputs[1] = MedVar::makeConst(16, 8);
  EXPECT_TRUE(validateSourceCallReturnReads(Func, callSlotImage(), Error))
      << Error;
}

TEST(SourceCallReturnReads, RepeatedReadsShareCompleteByteHistories) {
  auto Func = observedCallSlot();
  auto &Ops = Func.Blocks[0].Ops;
  const auto Call = Ops[4];
  auto Return = Ops[6];
  Return.Inputs[0] = temp(227);
  Ops.resize(4);
  for (int I = 0; I != 128; ++I) {
    Ops.push_back(op(NdOp::NOP, none(), {}));
    Ops.push_back(op(NdOp::LOAD, temp(100 + I), {temp(20)}));
  }
  Ops.insert(Ops.end(), {Call, Return});
  std::string Error;
  EXPECT_TRUE(validateSourceCallReturnReads(Func, callSlotImage(), Error, 8192))
      << Error;
  // A later observation still reaches the CALL, even when earlier reads of
  // the same bytes have populated the completed-history cache.
  Ops.insert(Ops.end() - 1, op(NdOp::LOAD, temp(300), {temp(20)}));
  EXPECT_FALSE(
      validateSourceCallReturnReads(Func, callSlotImage(), Error, 8192));
  EXPECT_NE(Error.find("physical CALL return slot"), std::string::npos)
      << Error;
}

TEST(SourceCallReturnReads, ALargeFunctionGetsWorkForEachOperation) {
  // The proof's linear passes visit every operation, of which long runs of
  // wide vector code have hundreds of thousands. The shared budget alone
  // runs out before the proof starts; the function's own share does not.
  auto Func = observedCallSlot();
  auto &Ops = Func.Blocks[0].Ops;
  Ops.erase(Ops.begin() + 5);
  Ops.back().Inputs[0] = MedVar::makeConst(0, 8);
  Ops.insert(Ops.begin() + 1, limits::ir::kSourceCallReturnReadWork,
             op(NdOp::NOP, none(), {}));
  std::string Error;
  EXPECT_FALSE(validateSourceCallReturnReads(Func, callSlotImage(), Error));
  EXPECT_NE(Error.find("work budget"), std::string::npos) << Error;
  EXPECT_TRUE(validateSourceCallReturnReads(Func, callSlotImage(), Error,
                                            sourceCallReturnReadWork(Func)))
      << Error;
}

TEST(SourceCallReturnReads, NonMemoryOperationsDoNotMultiplyByteHistories) {
  for (unsigned Written : {4u, 8u}) {
    auto Func = observedCallSlot();
    auto &Ops = Func.Blocks.front().Ops;
    Ops.insert(Ops.begin() + 5, op(NdOp::STORE, none(),
                                   {temp(20), MedVar::makeConst(29, Written)}));
    Ops.insert(Ops.begin() + 6, 2048, op(NdOp::NOP, none(), {}));
    std::string Error;
    EXPECT_EQ(validateSourceCallReturnReads(Func, callSlotImage(), Error, 8192),
              Written == 8)
        << Error;
    if (Written != 8)
      EXPECT_NE(Error.find("physical CALL return slot"), std::string::npos)
          << Error;
  }
}

TEST(SourceCallReturnReads, BoundedAllocationsSeparateTheFixedFrame) {
  for (bool Bounded : {false, true})
    for (bool Overlap : {false, true}) {
      auto Func = observedCallSlot();
      auto &Ops = Func.Blocks.front().Ops;
      if (!Overlap)
        Ops[2].Opcode = NdOp::INT_ADD;
      Ops.insert(Ops.begin() + 4,
                 {op(Bounded ? NdOp::INT_ZEXT : NdOp::COPY, temp(30),
                     {MedVar::makeUnspecified(Bounded ? 4 : 8, Arch::X64)}),
                  op(NdOp::INT_SUB, sp(2), {sp(1), temp(30)})});
      std::string Error;
      EXPECT_EQ(validateSourceCallReturnReads(Func, callSlotImage(), Error),
                Bounded && !Overlap)
          << Error;
    }
}

TEST(SourceCallReturnReads,
     AlignedUnboundedAllocationsKeepOnlyPossibleAliases) {
  for (Arch Architecture : {Arch::X86, Arch::X64}) {
    const unsigned Width = getTargetRegInfo(Architecture).PointerSize;
    const int Alignment = 2 * Width;
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (unsigned ReadWidth : {1u, Width, Width + 1})
        for (int Displacement = -Alignment; Displacement <= Alignment;
             ++Displacement) {
          SCOPED_TRACE(::testing::Message()
                       << int(Architecture) << ':' << int(Format) << ':'
                       << ReadWidth << ':' << Displacement);
          // An independent byte oracle includes negative allocations: the
          // mask establishes alignment, never a nonnegative size. A complete
          // period on each side covers every possible relative placement.
          bool Overlaps = false;
          for (int Count = -4 * Alignment; Count <= 4 * Alignment;
               Count += Alignment)
            for (unsigned I = 0; I < Width; ++I)
              for (unsigned J = 0; J < ReadWidth; ++J)
                Overlaps |=
                    -Count - int(Width) + int(I) == Displacement + int(J);
          auto Image = callSlotImage();
          Image.Arch = Architecture;
          Image.Format = Format;
          auto Func = observedCallSlot();
          auto &Ops = Func.Blocks.front().Ops;
          Ops[2].Opcode = NdOp::INT_ADD;
          Ops[2].Inputs[1] = MedVar::makeConst(
              uint64_t(Displacement) & (Width == 4 ? UINT32_MAX : UINT64_MAX),
              Width);
          Ops.insert(
              Ops.begin() + 4,
              {op(NdOp::INT_AND, temp(30),
                  {MedVar::makeUnspecified(Width, Architecture),
                   MedVar::makeConst(uint64_t(-Alignment) &
                                         (Width == 4 ? UINT32_MAX : UINT64_MAX),
                                     Width)}),
               op(NdOp::INT_SUB, sp(2), {sp(1), temp(30)})});
          for (auto &Op : Ops) {
            Op.Output.TheArch = Architecture;
            Op.Output.Size = Width;
            for (unsigned I = 0; I < Op.NumInputs; ++I) {
              Op.Inputs[I].TheArch = Architecture;
              Op.Inputs[I].Size = Width;
            }
          }
          Ops[3].Inputs[1].Size = ReadWidth;
          Ops[7].Output.Size = ReadWidth;
          Ops[8].Inputs[0].Size = ReadWidth;
          std::string Error;
          EXPECT_EQ(validateSourceCallReturnReads(Func, Image, Error),
                    !Overlaps)
              << Error;
          if (Overlaps)
            EXPECT_NE(Error.find("physical CALL return slot"),
                      std::string::npos);
        }
  }
}

TEST(SourceCallReturnReads, ResidueSeparationIncludesEveryCall) {
  auto Image = callSlotImage();
  Image.Segments.front().Data[16] = 0xe8;
  for (unsigned Mode = 0; Mode != 4; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Func = observedCallSlot();
    auto &Ops = Func.Blocks.front().Ops;
    Ops[2] = op(NdOp::COPY, temp(20), {sp(1)});
    Ops[5].Addr = 0x1015;
    Ops.insert(Ops.begin() + 4, {op(NdOp::INT_AND, temp(30),
                                    {MedVar::makeUnspecified(8, Arch::X64),
                                     MedVar::makeConst(~uint64_t{15}, 8)}),
                                 op(NdOp::INT_SUB, sp(2), {sp(1), temp(30)})});
    auto Second = op(NdOp::CALL, temp(31), {MedVar::makeConst(0x2000, 8)});
    Second.Addr = 0x1010;
    Ops.insert(
        Ops.begin() + 7,
        {op(NdOp::INT_ADD, sp(3),
            {sp(2), Mode == 2 ? MedVar::makeUnspecified(8, Arch::X64)
                              : MedVar::makeConst(Mode == 1 ? 8 : 0, 8)}),
         Second});
    std::string Error;
    auto Encoding = Image;
    if (Mode == 3)
      Encoding.Segments.front().Data[16] = 0x66;
    EXPECT_EQ(validateSourceCallReturnReads(Func, Encoding, Error), Mode == 0)
        << Error;
    std::vector<MedCallReturnRead> Deferred;
    EXPECT_TRUE(validateSourceCallReturnReads(
        Func, Encoding, Error, limits::ir::kSourceCallReturnReadWork, nullptr,
        nullptr, &Deferred))
        << Error;
    EXPECT_EQ(Deferred.size(), Mode == 0 ? 0u : 1u);
  }
}

TEST(SourceCallReturnReads, BoundedCallResultsKeepPhysicalSlotChecks) {
  auto Image = callSlotImage();
  Image.Segments.front().Data[16] = 0xe8;
  for (bool HasRange : {false, true})
    for (bool Negative : {false, true}) {
      auto Func = observedCallSlot();
      auto &Ops = Func.Blocks.front().Ops;
      // The saved word is above both call slots when the allocation only
      // lowers SP. A signed negative count can instead raise it into that word.
      Ops[2].Opcode = NdOp::INT_ADD;
      auto Result = temp(40);
      Result.Kind = MedVar::Reg;
      Result.RegOff = getTargetRegInfo(Image.Arch).IntReturnReg;
      auto Query = op(NdOp::CALL, Result, {MedVar::makeConst(0x2000, 8)});
      Query.Addr = 0x1008;
      auto Narrow = temp(41);
      Narrow.Size = 4;
      Ops[4].Addr = 0x1010;
      Ops[4].Inputs[0] = MedVar::makeConst(0x3000, 8);
      Ops[5].Addr = 0x1015;
      Ops.insert(Ops.begin() + 4,
                 {Query,
                  op(NdOp::SUBBYTES, Narrow, {Result, MedVar::makeConst(0, 4)}),
                  op(NdOp::INT_SEXT, temp(42), {Narrow}),
                  op(NdOp::INT_SUB, sp(2), {sp(1), temp(42)})});
      MedCallReturnRanges Ranges;
      if (HasRange)
        Ranges.try_emplace(
            0x2000, MedIntegerReturnRange{Image.Arch, 8, 0,
                                          Negative ? UINT32_MAX : UINT16_MAX});
      std::string Error;
      EXPECT_EQ(validateSourceCallReturnReads(
                    Func, Image, Error, limits::ir::kSourceCallReturnReadWork,
                    nullptr, &Ranges),
                HasRange && !Negative)
          << Error;
      if (!HasRange || Negative)
        EXPECT_NE(Error.find("physical CALL return slot"), std::string::npos);
    }
}

TEST(SourceCallReturnReads, NativeWidthExtentsDoNotHidePhysicalCallSlots) {
  for (Arch Architecture : {Arch::X86, Arch::X64}) {
    const auto Width = getTargetRegInfo(Architecture).PointerSize;
    const uint64_t Maximum = (uint64_t{1} << (Width * 8 - 1)) - 1;
    const uint64_t Mask = (Maximum << 1) | 1;
    for (bool WrapSlot : {false, true})
      for (bool WrapLoad : {false, true})
        for (bool HasRange : {false, true}) {
          SCOPED_TRACE(::testing::Message()
                       << int(Architecture) << ':' << WrapSlot << ':'
                       << WrapLoad << ':' << HasRange);
          const uint64_t MaxCount = Maximum - 64 - (WrapSlot ? 0 : Width - 1);
          const uint64_t Address =
              WrapLoad ? Maximum - Width / 2 + 1 : Maximum - Width + 2;
          const unsigned ReadWidth = WrapLoad ? Width : 1;
          // Independently enumerate the bytes in native modular arithmetic.
          // SP itself fits in both cases; its push or the load can cross the
          // signed coordinate boundary and alias the other interval.
          const uint64_t CallEnd = (uint64_t{0} - 64 - MaxCount) & Mask;
          bool Overlaps = false;
          for (unsigned I = 0; I < Width; ++I)
            for (unsigned J = 0; J < ReadWidth; ++J)
              Overlaps |=
                  ((CallEnd - Width + I) & Mask) == ((Address + J) & Mask);
          ASSERT_EQ(Overlaps, WrapSlot || WrapLoad);

          auto Image = callSlotImage();
          Image.Arch = Architecture;
          Image.Segments.front().Data[16] = 0xe8;
          auto Func = observedCallSlot();
          Func.FrameSize = 64;
          auto Result = temp(40);
          Result.Kind = MedVar::Reg;
          Result.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
          auto &Ops = Func.Blocks.front().Ops;
          Ops = {
              op(NdOp::COPY, sp(0), {sp(0)}),
              op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(64, Width)}),
              op(NdOp::CALL, Result, {MedVar::makeConst(0x2000, Width)}),
              op(NdOp::INT_SUB, sp(2), {sp(1), Result}),
              op(NdOp::INT_ADD, temp(41),
                 {sp(0), MedVar::makeConst(Address, Width)}),
              op(NdOp::STORE, none(), {temp(41), MedVar::makeConst(19, Width)}),
              op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, Width)}),
              op(NdOp::LOAD, temp(42), {temp(41)}),
              op(NdOp::RETURN, none(), {temp(42)})};
          for (auto &Op : Ops) {
            Op.Output.TheArch = Architecture;
            Op.Output.Size = Width;
            for (unsigned I = 0; I < Op.NumInputs; ++I) {
              Op.Inputs[I].TheArch = Architecture;
              Op.Inputs[I].Size = Width;
            }
          }
          Ops[2].Addr = 0x1008;
          Ops[6].Addr = 0x1010;
          Ops[7].Addr = 0x1015;
          Ops[5].Inputs[1].Size = ReadWidth;
          Ops[7].Output.Size = ReadWidth;
          Ops[8].Inputs[0].Size = ReadWidth;
          MedCallReturnRanges Ranges;
          Ranges.try_emplace(
              0x2000, MedIntegerReturnRange{Architecture, Width, 0, MaxCount});
          std::string Error;
          const bool Safe = validateSourceCallReturnReads(
              Func, Image, Error, limits::ir::kSourceCallReturnReadWork,
              nullptr, HasRange ? &Ranges : nullptr);
          EXPECT_EQ(Safe, HasRange && !WrapSlot && !WrapLoad) << Error;
          if (!Safe)
            EXPECT_NE(Error.find(WrapLoad ? "native stack-offset"
                                          : "physical CALL return slot"),
                      std::string::npos)
                << Error;
        }
  }
}

TEST(SourceCallReturnReads, SparseStackWritesNeedOnlyOneOperationScan) {
  auto Func = observedCallSlot();
  auto &Ops = Func.Blocks.front().Ops;
  Ops[2].Inputs[1] = MedVar::makeConst(16, 8);
  Ops.insert(Ops.begin() + 4, 2048, op(NdOp::NOP, none(), {}));
  std::string Error;
  EXPECT_TRUE(validateSourceCallReturnReads(Func, callSlotImage(), Error, 4352))
      << Error;
  Ops[2].Inputs[1] = MedVar::makeConst(8, 8);
  EXPECT_FALSE(
      validateSourceCallReturnReads(Func, callSlotImage(), Error, 4352));
  EXPECT_NE(Error.find("physical CALL return slot"), std::string::npos)
      << Error;
}

TEST(SourceCallReturnReads, ManyCallsShareTheConvergedStackBasis) {
  for (bool Cycle : {false, true})
    for (bool Reversed : {false, true}) {
      SCOPED_TRACE(testing::Message() << Cycle << ":" << Reversed);
      auto Func = observedCallSlot();
      auto &Entry = Func.Blocks.front();
      const auto Call = Entry.Ops[4];
      const auto Load = Entry.Ops[5];
      Entry.Ops.resize(3);
      Entry.Ops[2].Opcode = NdOp::INT_ADD;
      Entry.Ops[2].Inputs[1] = MedVar::makeConst(16, 8);
      Entry.Succs = {1};
      constexpr int Blocks = 128;
      for (int I = 1; I <= Blocks; ++I) {
        MedBlock Block;
        Block.Id = I;
        Block.StartAddr = 0x2000 + I * 32;
        Block.Preds = {I - 1};
        if (I < Blocks)
          Block.Succs = {I + 1};
        Block.Ops.assign(24, op(NdOp::NOP, none(), {}));
        Block.Ops.push_back(Call);
        Block.Ops.push_back(Load);
        Func.Blocks.push_back(std::move(Block));
      }
      if (Cycle) {
        Func.Blocks.back().Succs = {1};
        Func.Blocks[1].Preds.push_back(Blocks);
      }
      if (Reversed)
        std::reverse(Func.Blocks.begin() + 1, Func.Blocks.end());
      std::string Error;
      EXPECT_TRUE(
          validateSourceCallReturnReads(Func, callSlotImage(), Error, 16384))
          << Error;
      // Sharing the stack analysis must retain the physical return-slot
      // hazard when the same graph actually reads that slot.
      Func.Blocks[0].Ops[2].Opcode = NdOp::INT_SUB;
      Func.Blocks[0].Ops[2].Inputs[1] = MedVar::makeConst(8, 8);
      EXPECT_FALSE(
          validateSourceCallReturnReads(Func, callSlotImage(), Error, 16384));
      EXPECT_NE(Error.find("physical CALL return slot"), std::string::npos)
          << Error;
    }
}

TEST(SourceCallReturnReads, BackedgeConflictsCannotPublishAProvisionalBasis) {
  for (bool Reversed : {false, true}) {
    auto Func = observedCallSlot();
    auto &Entry = Func.Blocks.front();
    const auto Call = Entry.Ops[4];
    const auto Load = Entry.Ops[5];
    Entry.Ops.resize(3);
    Entry.Ops[2].Opcode = NdOp::INT_ADD;
    Entry.Ops[2].Inputs[1] = MedVar::makeConst(16, 8);
    Entry.Succs = {1};
    MedBlock Loop;
    Loop.Id = 1;
    Loop.StartAddr = 0x2000;
    Loop.Preds = {0, 2};
    Loop.Succs = {2};
    Loop.Ops = {Call, Load};
    Func.Blocks.push_back(Loop);
    MedBlock Backedge;
    Backedge.Id = 2;
    Backedge.StartAddr = 0x3000;
    Backedge.Preds = {1};
    Backedge.Succs = {1};
    Backedge.Ops = {
        op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(24, 8)})};
    Func.Blocks.push_back(Backedge);
    if (Reversed)
      std::swap(Func.Blocks[1], Func.Blocks[2]);
    std::string Error;
    EXPECT_FALSE(validateSourceCallReturnReads(Func, callSlotImage(), Error));
    EXPECT_NE(Error.find("physical CALL return slot"), std::string::npos)
        << Error;
  }
}

TEST(SourceCallReturnReads, TailJumpsDoNotAcquireAPush) {
  std::string Error;
  EXPECT_TRUE(validateSourceCallReturnReads(observedCallSlot(),
                                            callSlotImage(0xe9), Error))
      << Error;
  EXPECT_FALSE(validateSourceCallReturnReads(observedCallSlot(),
                                             callSlotImage(0x90), Error));
}

TEST(SourceCallReturnReads, LocalByteWritesBoundExceptionalEntryObservations) {
  for (bool Incoming : {false, true})
    for (unsigned Bytes : {0u, 1u, 8u}) {
      SCOPED_TRACE(testing::Message() << Incoming << ":" << Bytes);
      auto Func = observedCallSlot();
      auto &Block = Func.Blocks.front();
      if (Incoming)
        Block.ExceptionalPreds.emplace_back(-1, Block.StartAddr);
      else
        Block.ExceptionalSuccs.emplace_back(-1, 0x3000);
      if (Bytes)
        Block.Ops.insert(
            Block.Ops.begin() + 5,
            op(NdOp::STORE, none(), {temp(20), MedVar::makeConst(29, Bytes)}));
      std::string Error;
      EXPECT_EQ(validateSourceCallReturnReads(Func, callSlotImage(), Error),
                Bytes == 8)
          << Error;
      // Reading before CALL is protected by the initial complete store,
      // including when dispatch can enter this block exceptionally.
      Func = observedCallSlot();
      if (Incoming)
        Func.Blocks[0].ExceptionalPreds.emplace_back(-1, Func.Entry);
      else
        Func.Blocks[0].ExceptionalSuccs.emplace_back(-1, 0x3000);
      std::swap(Func.Blocks[0].Ops[4], Func.Blocks[0].Ops[5]);
      EXPECT_TRUE(validateSourceCallReturnReads(Func, callSlotImage(), Error))
          << Error;
      // Without that local definition, an exceptional entry cannot inherit
      // the ordinary caller's frame history merely from its normal CFG.
      if (Incoming) {
        Func.Blocks[0].Ops.erase(Func.Blocks[0].Ops.begin() + 3);
        EXPECT_FALSE(
            validateSourceCallReturnReads(Func, callSlotImage(), Error));
        EXPECT_NE(Error.find("exceptional entry"), std::string::npos);
      }
    }
}

MedFunc exceptionalCallSlot(va_t Source) {
  auto Func = observedCallSlot();
  MedBlock Handler;
  Handler.Id = 1;
  Handler.StartAddr = 0x1020;
  Handler.Ops = {Func.Blocks[0].Ops[5], Func.Blocks[0].Ops[6]};
  Handler.Ops[0].Addr = Handler.StartAddr;
  auto &Entry = Func.Blocks[0];
  Entry.Ops.resize(5);
  Entry.Ops[3].Addr = 0x1006;
  Entry.Ops.push_back(
      op(NdOp::STORE, none(), {temp(20), MedVar::makeConst(29, 8)}));
  Entry.Ops.back().Addr = 0x100d;
  Entry.Ops.push_back(op(NdOp::COPY, temp(23), {MedVar::makeConst(31, 8)}));
  Entry.Ops.back().Addr = 0x1010;
  Entry.ExceptionalSuccs.emplace_back(Handler.Id, Handler.StartAddr,
                                      ExceptionalEdgeKind::SEHFilter, 0, -1,
                                      Source);
  Handler.ExceptionalPreds = Entry.ExceptionalSuccs;
  Handler.ExceptionalPreds[0].BlockId = Entry.Id;
  Func.Blocks.push_back(std::move(Handler));
  return Func;
}

TEST(SourceCallReturnReads, ExceptionalSourcesRetainEveryPossibleCallWrite) {
  for (va_t Source :
       {va_t{0x1006}, va_t{0x1008}, va_t{0x100d}, va_t{0x1010}, InvalidVA})
    for (unsigned Bytes : {0u, 4u, 8u}) {
      SCOPED_TRACE(testing::Message() << Source << ":" << Bytes);
      auto Func = exceptionalCallSlot(Source);
      if (Bytes)
        Func.Blocks[1].Ops.insert(
            Func.Blocks[1].Ops.begin(),
            op(NdOp::STORE, none(), {temp(20), MedVar::makeConst(37, Bytes)}));
      std::string Error;
      // The filter can observe a CALL push even if the throwing CALL never
      // returns. A later parent store helps only when it definitely completed
      // before the exception; a handler store kills just its own bytes.
      EXPECT_EQ(validateSourceCallReturnReads(Func, callSlotImage(), Error),
                Bytes == 8 || Source == 0x1006 || Source == 0x1010)
          << Error;
    }
}

TEST(SourceCallReturnReads, ExceptionalHistoryRequiresTheCurrentSourceEdge) {
  for (unsigned Change = 0; Change != 5; ++Change) {
    SCOPED_TRACE(Change);
    auto Func = exceptionalCallSlot(0x1010);
    auto &Entry = Func.Blocks[0];
    auto &Handler = Func.Blocks[1];
    switch (Change) {
    case 0:
      Entry.ExceptionalSuccs.clear();
      break;
    case 1:
      Handler.ExceptionalPreds.clear();
      break;
    case 2:
      Handler.ExceptionalPreds[0].SourceVA = 0x1006;
      break;
    case 3:
      Entry.ExceptionalSuccs[0].SourceVA = 0x1030;
      Handler.ExceptionalPreds[0].SourceVA = 0x1030;
      break;
    case 4:
      Entry.ExceptionalSuccs[0].TargetVA = 0x1030;
      Handler.ExceptionalPreds[0].TargetVA = 0x1030;
      break;
    }
    std::string Error;
    EXPECT_FALSE(validateSourceCallReturnReads(Func, callSlotImage(), Error));
    EXPECT_NE(Error.find("exceptional entry"), std::string::npos) << Error;
  }
}

TEST(SourceCallReturnReads, RestoredRegistrationStacksNeedFreshSourceFacts) {
  for (unsigned Change = 0; Change != 12; ++Change) {
    SCOPED_TRACE(Change);
    auto Func = observedCallSlot();
    auto &Ops = Func.Blocks[0].Ops;
    Ops[2].Inputs[1].ConstVal = 4;
    const auto Call = Ops[4], Load = Ops[5], Return = Ops[6];
    Ops.resize(4);
    Ops.push_back(op(NdOp::INT_SUB, temp(23),
                     {sp(1), MedVar::makeConst(Change == 11 ? 0 : 16, 8)}));
    Ops.push_back(
        op(NdOp::INT_ADD, temp(24), {sp(1), MedVar::makeConst(8, 8)}));
    Ops.push_back(op(NdOp::STORE, none(), {temp(24), temp(23)}));
    Ops.push_back(op(NdOp::LOAD, temp(25), {temp(24)}));
    Ops.push_back(op(NdOp::COPY, sp(2), {temp(25)}));
    Ops.insert(Ops.end(), {Call, Load, Return});
    for (size_t I = 0; I < Ops.size(); ++I) {
      auto &Op = Ops[I];
      Op.Addr = I == 9 ? 0x1008 : 0x1100 + I;
      Op.OriginSeq = 0;
      Op.Output.TheArch = Arch::X86;
      if (Op.Output.Size)
        Op.Output.Size = 4;
      for (unsigned K = 0; K < Op.NumInputs; ++K) {
        Op.Inputs[K].TheArch = Arch::X86;
        Op.Inputs[K].Size = 4;
      }
    }
    LowFunc Source;
    Source.Entry = Func.Entry;
    Source.ExceptionMetadata.emplace();
    auto &EH = *Source.ExceptionMetadata;
    EH.CodeRange = {Func.Entry, 0x1200};
    EH.ParseStatus = ExceptionParseStatus::Complete;
    EH.Encoding = ExceptionEncoding::X86ScopeTableEH3;
    EH.Registration.emplace();
    Source.RegistrationStates.emplace();
    auto &States = *Source.RegistrationStates;
    States.Complete = States.CallbackStatesComplete =
        States.RegistrationLifetimeComplete = true;
    States.FrameValues = {{Ops[1].Addr, 0, -28},
                          {Ops[8].Addr, 0, Change == 11 ? -28 : -44}};
    Source.Blocks.emplace_back();
    auto ToLow = [](const MedVar &V) {
      return V.isConst()             ? NdVar::cst(V.ConstVal, V.Size)
             : V.Kind == MedVar::Reg ? NdVar::reg(V.RegOff, V.Size)
                                     : NdVar::tmp(V.Id, V.Size);
    };
    for (const auto &Op : Ops) {
      LowOp Original;
      Original.Addr = Op.Addr;
      Original.Seq = Op.OriginSeq;
      Original.Opcode = Op.Opcode;
      Original.Output = ToLow(Op.Output);
      for (unsigned K = 0; K < Op.NumInputs; ++K)
        Original.addInput(ToLow(Op.Inputs[K]));
      Source.Blocks[0].Ops.push_back(Original);
    }
    auto Image = callSlotImage();
    Image.Arch = Arch::X86;
    Image.Format = BinaryFormat::COFF;
    switch (Change) {
    case 2:
      States.Complete = false;
      break;
    case 3:
      States.CallbackStatesComplete = false;
      break;
    case 4:
      States.RegistrationLifetimeComplete = false;
      break;
    case 5:
      Ops[8].OriginSeq = 1;
      break;
    case 6:
      Source.Blocks[0].Ops[8].Opcode = NdOp::INT_ZEXT;
      break;
    case 7:
      Source.Blocks[0].Ops[9].Inputs[0].Offset += 4;
      break;
    case 8:
      EH.Registration->RealignedFrame.emplace();
      break;
    case 9:
      Image.Format = BinaryFormat::ELF;
      break;
    case 10:
      States.FrameValues[1].EstablishedFrameOffset.reset();
      break;
    }
    std::string Error;
    EXPECT_EQ(validateSourceCallReturnReads(
                  Func, Image, Error, limits::ir::kSourceCallReturnReadWork,
                  Change == 1 ? nullptr : &Source),
              Change == 0)
        << Error;
  }
}

/// Convert an x64-shaped fixture to PE32 widths, keeping narrower stores.
void useX86Widths(MedFunc &Func) {
  for (auto &Block : Func.Blocks)
    for (auto &Op : Block.Ops) {
      Op.Output.TheArch = Arch::X86;
      if (Op.Output.Size)
        Op.Output.Size = 4;
      for (unsigned K = 0; K < Op.NumInputs; ++K) {
        Op.Inputs[K].TheArch = Arch::X86;
        if (Op.Inputs[K].Size == 8)
          Op.Inputs[K].Size = 4;
      }
    }
}

/// The source of an EH3/EH4 parent whose registration-state proof is
/// incomplete.
LowFunc incompleteRegistration(va_t Entry, ExceptionEncoding Encoding,
                               int32_t SeededLevel) {
  LowFunc Source;
  Source.Entry = Entry;
  Source.ExceptionMetadata.emplace();
  auto &EH = *Source.ExceptionMetadata;
  EH.CodeRange = {Entry, 0x1200};
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.Encoding = Encoding;
  EH.Registration.emplace();
  EH.Registration->HandlerVA = 0x2800;
  EH.Registration->ScopeTableVA = 0x3000;
  EH.Registration->SeededTryLevel = SeededLevel;
  Source.RegistrationStates.emplace();
  return Source;
}

/// An EH4 prologue pushes the record (seeded level, scope table, handler)
/// with its node at entry-20, saves the stack in SavedESP at entry-28, and
/// reloads it before a CALL. A local at entry-36 is read after the CALL.
MedFunc savedStackReload(unsigned Change) {
  auto Func = observedCallSlot();
  auto &Ops = Func.Blocks[0].Ops;
  Ops[2].Inputs[1].ConstVal = 4;
  const auto Call = Ops[4], Load = Ops[5], Return = Ops[6];
  Ops.resize(4);
  auto At = [&](int64_t Offset, int Temp) {
    Ops.push_back(op(NdOp::INT_ADD, temp(Temp),
                     {sp(1), MedVar::makeConst(uint64_t(Offset), 8)}));
  };
  const auto Push = [&](int64_t Offset, int Temp, uint64_t Value) {
    At(Offset, Temp);
    Ops.push_back(
        op(NdOp::STORE, none(), {temp(Temp), MedVar::makeConst(Value, 8)}));
  };
  Push(24, 30, Change == 6 || Change == 9 ? 0xffffffffu : 0xfffffffeu);
  Push(20, 31, 0x3000);
  Push(16, 32, Change == 5 ? 0x2804 : 0x2800);
  Ops.push_back(op(NdOp::INT_SUB, temp(23), {sp(1), MedVar::makeConst(16, 8)}));
  At(4, 24);
  Ops.push_back(
      op(NdOp::STORE, none(),
         {temp(24), Change == 7 ? MedVar::makeConst(0x500, 8) : temp(23)}));
  if (Change == 3) {
    Ops.push_back(
        op(NdOp::INT_SUB, temp(26), {sp(1), MedVar::makeConst(20, 8)}));
    Ops.push_back(op(NdOp::STORE, none(), {temp(24), temp(26)}));
  }
  if (Change == 4)
    Ops.push_back(op(NdOp::STORE, none(), {temp(24), MedVar::makeConst(0, 2)}));
  if (Change == 8)
    Ops.push_back(op(NdOp::ATOMIC_XCHG, temp(27), {temp(24), temp(23)}));
  Ops.push_back(op(NdOp::LOAD, temp(25), {temp(24)}));
  Ops.push_back(op(NdOp::COPY, sp(2), {temp(25)}));
  Ops.insert(Ops.end(), {Call, Load, Return});
  for (size_t I = 0; I < Ops.size(); ++I) {
    Ops[I].Addr = Ops[I].Opcode == NdOp::CALL ? 0x1008 : 0x1100 + I;
    Ops[I].OriginSeq = 0;
  }
  useX86Widths(Func);
  return Func;
}

TEST(SourceCallReturnReads, RegistrationProtocolPlacesSavedStackReloads) {
  for (unsigned Change = 0; Change != 10; ++Change) {
    SCOPED_TRACE(Change);
    const auto Func = savedStackReload(Change);
    auto Image = callSlotImage();
    Image.Arch = Arch::X86;
    Image.Format = BinaryFormat::COFF;
    auto Source = incompleteRegistration(
        Func.Entry,
        Change == 9 ? ExceptionEncoding::X86ScopeTableEH3
                    : ExceptionEncoding::X86ScopeTableEH4,
        Change == 9 ? -1 : -2);
    if (Change == 2)
      Source.RegistrationStates->Complete =
          Source.RegistrationStates->RegistrationLifetimeComplete = true;
    // Without a complete state proof, the reload holds the saved entry-48
    // only by the frame protocol: one exact stack value saved in the word
    // below the node of the pushed record. Then the CALL's slot ends at
    // entry-48, below the local.
    std::string Error;
    const bool Proved = validateSourceCallReturnReads(
        Func, Image, Error, limits::ir::kSourceCallReturnReadWork,
        Change == 1 ? nullptr : &Source);
    EXPECT_EQ(Proved, Change == 0 || Change == 9) << Error;
    if (!Proved)
      EXPECT_NE(Error.find("physical CALL return slot"), std::string::npos)
          << Error;
  }
}

/// A filter entered by the runtime: ESP and EBP are its stack and frame
/// roots. It pushes two words, CALLs, then reads the parent's words at
/// entry-12 and entry+4 through EBP. A slot taken for an entry-relative push
/// (entry-12, or entry+4 above the root) would cover one of them.
MedFunc runtimeCallback(unsigned Change) {
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "callback_slot";
  Func.FrameSize = 40;
  const auto Frame = [](int Version) { return reg(4, reg::RBP, Version); };
  MedBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = Func.Entry;
  Entry.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
               op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(32, 8)}),
               op(NdOp::COPY, temp(50), {MedVar::makeConst(7, 8)}),
               op(NdOp::RETURN, none(), {})};
  Entry.Ops[0].Addr = 0x1000;
  Entry.Ops[1].Addr = 0x1001;
  Entry.Ops[2].Addr = 0x1010;
  Entry.Ops[3].Addr = 0x1011;
  MedBlock Filter;
  Filter.Id = 1;
  Filter.StartAddr = 0x1040;
  Filter.Ops = {
      op(NdOp::COPY, sp(7), {sp(0)}),
      op(NdOp::COPY, Frame(3), {Frame(0)}),
      op(Change == 2 ? NdOp::INT_ADD : NdOp::INT_SUB, sp(8),
         {sp(7), MedVar::makeConst(8, 8)}),
      op(NdOp::CALL, temp(51), {MedVar::makeConst(0x2000, 8)}),
      op(NdOp::INT_SUB, temp(40), {Frame(3), MedVar::makeConst(8, 8)}),
      op(NdOp::LOAD, temp(41), {temp(40)}),
      op(NdOp::INT_ADD, temp(42), {Frame(3), MedVar::makeConst(8, 8)}),
      op(NdOp::LOAD, temp(43), {temp(42)}),
      op(NdOp::INT_ADD, temp(44), {temp(41), temp(43)}),
      op(NdOp::RETURN, none(), {temp(44)})};
  const va_t Addresses[] = {0x1040, 0x1040, 0x1044, 0x1048, 0x104d,
                            0x1050, 0x1053, 0x1056, 0x1059, 0x105c};
  for (size_t I = 0; I < Filter.Ops.size(); ++I)
    Filter.Ops[I].Addr = Addresses[I];
  Filter.Ops[0].RegistrationRoot =
      MedOp::RegistrationRootKind::CallbackStackPointer;
  Filter.Ops[1].RegistrationRoot =
      MedOp::RegistrationRootKind::EstablishedFramePointer;
  for (auto *Root : {&Filter.Ops[0], &Filter.Ops[1]})
    Root->OriginSeq = Change == 1 && Root == &Filter.Ops[0] ? 0 : -1;
  Entry.ExceptionalSuccs.emplace_back(Filter.Id, Filter.StartAddr,
                                      ExceptionalEdgeKind::SEHFilter, 0, -1,
                                      0x1010);
  Filter.ExceptionalPreds = Entry.ExceptionalSuccs;
  Filter.ExceptionalPreds[0].BlockId = Entry.Id;
  Func.Blocks.push_back(std::move(Entry));
  Func.Blocks.push_back(std::move(Filter));
  useX86Widths(Func);
  return Func;
}

TEST(SourceCallReturnReads, RuntimeCallbackStacksStayBelowTheParentFrame) {
  for (unsigned Change = 0; Change != 4; ++Change) {
    SCOPED_TRACE(Change);
    const auto Func = runtimeCallback(Change);
    auto Image = callSlotImage();
    Image.Arch = Arch::X86;
    Image.Format = BinaryFormat::COFF;
    Image.Segments[0].Size = 128;
    Image.Segments[0].Data.resize(128, 0x90);
    Image.Segments[0].Data[0x48] = 0xe8;
    const auto Source = incompleteRegistration(
        Func.Entry, ExceptionEncoding::X86ScopeTableEH4, -2);
    // The runtime runs the filter on its dispatcher stack, below the parent
    // frame, so a CALL at or below the filter's stack root cannot write the
    // parent's words. A CALL above that root, or a stack without the checked
    // root, has no such separation.
    std::string Error;
    EXPECT_EQ(validateSourceCallReturnReads(
                  Func, Image, Error, limits::ir::kSourceCallReturnReadWork,
                  Change == 3 ? nullptr : &Source),
              Change == 0)
        << Error;
  }
}

TEST(SourceCallReturnReads, AStoreOnAnotherPathDoesNotHideACall) {
  auto Func = observedCallSlot();
  auto &Entry = Func.Blocks[0];
  const auto Call = Entry.Ops[4];
  const auto Load = Entry.Ops[5];
  const auto Return = Entry.Ops[6];
  const auto Store = Entry.Ops[3];
  Entry.Ops.resize(4);
  Entry.Succs = {1, 2};
  MedBlock Left, Right, Join;
  Left.Id = 1;
  Left.Preds = {0};
  Left.Succs = {3};
  Left.Ops = {Call};
  Right.Id = 2;
  Right.Preds = {0};
  Right.Succs = {3};
  Right.Ops = {Store};
  Join.Id = 3;
  Join.Preds = {1, 2};
  Join.Ops = {Load, Return};
  Func.Blocks.insert(Func.Blocks.end(), {Left, Right, Join});
  std::string Error;
  EXPECT_FALSE(validateSourceCallReturnReads(Func, callSlotImage(), Error));
  Func.Blocks[1].Ops.push_back(Store);
  EXPECT_TRUE(validateSourceCallReturnReads(Func, callSlotImage(), Error))
      << Error;
}

TEST(SourceCallReturnReads, DistinctSlotsShareOneBackwardHistory) {
  // A CALL at an unknown stack position may write any slot. Each of many
  // slots is written again after it and read only after a long chain of
  // blocks, so every slot's history crosses the whole chain. Those histories
  // must cross it together, not once per observed byte.
  constexpr int Slots = 64, Chain = 512;
  for (int Missing : {-1, 0, 41}) {
    SCOPED_TRACE(Missing);
    auto Func = observedCallSlot();
    auto &Entry = Func.Blocks[0];
    const auto Call = Entry.Ops[4];
    Entry.Ops.resize(2);
    Entry.Ops[1].Inputs[1] = MedVar::makeConst(8 * Slots + 32, 8);
    std::vector<MedOp> Loads;
    for (int Slot = 0; Slot < Slots; ++Slot) {
      Entry.Ops.push_back(op(NdOp::INT_ADD, temp(100 + Slot),
                             {sp(1), MedVar::makeConst(8 * Slot, 8)}));
      Loads.push_back(op(NdOp::LOAD, temp(300 + Slot), {temp(100 + Slot)}));
      Loads.back().Addr = 0x2000 + Slot;
    }
    Entry.Ops.push_back(
        op(NdOp::COPY, sp(2), {MedVar::makeUnspecified(8, Arch::X64)}));
    Entry.Ops.push_back(Call);
    for (int Slot = 0; Slot < Slots; ++Slot)
      if (Slot != Missing)
        Entry.Ops.push_back(op(NdOp::STORE, none(),
                               {temp(100 + Slot), MedVar::makeConst(Slot, 8)}));
    Entry.Succs = {1};
    for (int Id = 1; Id <= Chain; ++Id) {
      MedBlock Block;
      Block.Id = Id;
      Block.StartAddr = 0x3000 + Id;
      Block.Preds = {Id - 1};
      if (Id < Chain)
        Block.Succs = {Id + 1};
      Func.Blocks.push_back(std::move(Block));
    }
    auto &Reads = Func.Blocks.back().Ops;
    Reads.insert(Reads.end(), Loads.begin(), Loads.end());
    Reads.push_back(op(NdOp::RETURN, none(), {temp(300)}));
    std::string Error;
    EXPECT_EQ(
        validateSourceCallReturnReads(Func, callSlotImage(), Error, 16384),
        Missing < 0)
        << Error;
    if (Missing >= 0)
      EXPECT_NE(Error.find("load at 0x" + llvm::utohexstr(0x2000 + Missing) +
                           " observes a physical CALL return slot from 0x1008"),
                std::string::npos)
          << Error;
  }
}

TEST(SourceCallReturnReads, ALaterCallCanReachTheNextLoopIteration) {
  auto Func = observedCallSlot();
  auto &Entry = Func.Blocks[0];
  const auto Call = Entry.Ops[4];
  const auto Load = Entry.Ops[5];
  Entry.Ops.resize(4);
  Entry.Succs = {1};
  MedBlock Loop;
  Loop.Id = 1;
  Loop.Preds = {0, 1};
  Loop.Succs = {1};
  Loop.Ops = {Load, Call};
  Func.Blocks.push_back(Loop);
  std::string Error;
  EXPECT_FALSE(validateSourceCallReturnReads(Func, callSlotImage(), Error));
}

TEST(SourceCallReturnReads, BalancedLoopCallsSeparateOnlyProvenLocalBytes) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
    for (bool Drifts : {false, true})
      for (int Slot : {8, -8, -24}) {
        SCOPED_TRACE(testing::Message() << static_cast<int>(Format) << ":"
                                        << Drifts << ":" << Slot);
        auto Func = observedCallSlot();
        auto Image = callSlotImage();
        Image.Format = Format;
        Image.Segments[0].Data[16] = 0xe8;
        Image.Segments[0].Data[24] = 0xe8;
        auto &Entry = Func.Blocks[0];
        auto Load = Entry.Ops[5];
        Load.Addr = 0x1008;
        auto Call = Entry.Ops[4];
        Call.Addr = 0x1010;
        auto RestoredCall = Call;
        RestoredCall.Addr = 0x1018;
        RestoredCall.Output = temp(23);
        Entry.Ops.resize(4);
        Entry.Ops[2] =
            op(NdOp::INT_ADD, temp(20), {sp(1), MedVar::makeConst(Slot, 8)});
        Entry.Succs = {1};
        MedBlock Loop;
        Loop.Id = 1;
        Loop.StartAddr = 0x1008;
        Loop.Preds = {0, 1};
        Loop.Succs = {1};
        PhiNode Stack;
        Stack.Output = sp(2);
        Stack.Args = {{0, sp(1)}, {1, sp(4)}};
        Loop.Phis.push_back(std::move(Stack));
        Loop.Ops = {Load,
                    op(NdOp::INT_SUB, sp(3), {sp(2), MedVar::makeConst(16, 8)}),
                    Call,
                    op(NdOp::INT_ADD, sp(4),
                       {sp(3), MedVar::makeConst(Drifts ? 24 : 16, 8)}),
                    RestoredCall};
        Func.Blocks.push_back(std::move(Loop));
        std::string Error;
        EXPECT_EQ(validateSourceCallReturnReads(Func, Image, Error),
                  !Drifts && Slot == 8)
            << Error;
      }
}

TEST(SourceCallReturnReads,
     MissingStackAndMalformedGraphsDoNotGrantSeparation) {
  auto Func = observedCallSlot();
  Func.Blocks[0].Ops.insert(
      Func.Blocks[0].Ops.begin() + 4,
      op(NdOp::COPY, sp(2), {MedVar::makeUnspecified(8, Arch::X64)}));
  std::string Error;
  EXPECT_FALSE(validateSourceCallReturnReads(Func, callSlotImage(), Error));
  Func = observedCallSlot();
  Func.Blocks[0].Preds = {99};
  EXPECT_FALSE(validateSourceCallReturnReads(Func, callSlotImage(), Error));
  EXPECT_NE(Error.find("complete normal"), std::string::npos);
}

TEST(SourceCallReturnReads, LinkRegisterCallsDoNotWriteAStackSlot) {
  for (Arch Architecture : {Arch::ARM, Arch::AArch64}) {
    auto Image = callSlotImage();
    Image.Arch = Architecture;
    std::string Error;
    EXPECT_TRUE(validateSourceCallReturnReads(observedCallSlot(), Image, Error))
        << Error;
  }
}

TEST(SourceCallReturnReads,
     BudgetExhaustionNeverPublishesAnUncheckedProjection) {
  std::string Error;
  EXPECT_FALSE(validateSourceCallReturnReads(observedCallSlot(),
                                             callSlotImage(), Error, 0));
  EXPECT_NE(Error.find("work budget"), std::string::npos);
  EXPECT_TRUE(validateSourceCallReturnReads(observedCallSlot(),
                                            callSlotImage(0xe9), Error));
  EXPECT_TRUE(Error.empty());
}

TEST(SourceCallReturnReads, DeferredLoadsWaitForTheSettledObservation) {
  auto Func = observedCallSlot();
  Func.Blocks[0].Ops[5].OriginSeq = 7;
  std::vector<MedCallReturnRead> Deferred;
  std::string Error;
  EXPECT_TRUE(validateSourceCallReturnReads(
      Func, callSlotImage(), Error, limits::ir::kSourceCallReturnReadWork,
      nullptr, nullptr, &Deferred))
      << Error;
  ASSERT_EQ(Deferred.size(), 1u);
  EXPECT_EQ(Deferred[0].Load, 0x100du);
  EXPECT_EQ(Deferred[0].OriginSeq, 7);
  EXPECT_NE(Deferred[0].Diagnostic.find("physical CALL return slot"),
            std::string::npos);
  // Other refusals do not wait.
  EXPECT_FALSE(validateSourceCallReturnReads(Func, callSlotImage(), Error, 0,
                                             nullptr, nullptr, &Deferred));
  EXPECT_NE(Error.find("work budget"), std::string::npos);
  // The function returns the loaded value, so it is still refused, and the
  // diagnostic names what observes it.
  Func.CallReturnReads = {Deferred[0]};
  EXPECT_FALSE(validateObservedCallReturnReads(Func, callSlotImage(), Error));
  EXPECT_EQ(Error.rfind(Deferred[0].Diagnostic + "; ", 0), 0u) << Error;
  EXPECT_NE(Error.find("the RETURN at 0x0 returns the value"),
            std::string::npos)
      << Error;
}

TEST(SourceCallReturnReads, EachDeferredLoadLeavesTheProofOnce) {
  // Two loads after the CALL read its slot; one on the other path reads the
  // same bytes after a store rewrote them. The proof records each of the two
  // once, and what it then proves about the third stands.
  auto Func = observedCallSlot();
  auto &Entry = Func.Blocks[0];
  const auto Store = Entry.Ops[3];
  const auto Call = Entry.Ops[4];
  auto Load = Entry.Ops[5];
  Entry.Ops.resize(4);
  Entry.Succs = {1, 2};
  MedBlock Called, Rewritten;
  Called.Id = 1;
  Called.StartAddr = 0x1008;
  Called.Preds = {0};
  Called.Ops = {Call, Load};
  Load.Output = temp(23);
  Load.Addr = 0x1010;
  Called.Ops.push_back(Load);
  Called.Ops.push_back(op(NdOp::RETURN, none(), {temp(22)}));
  Rewritten.Id = 2;
  Rewritten.StartAddr = 0x1020;
  Rewritten.Preds = {0};
  Load.Output = temp(24);
  Load.Addr = 0x1024;
  Rewritten.Ops = {Store, Load, op(NdOp::RETURN, none(), {temp(24)})};
  Func.Blocks.insert(Func.Blocks.end(), {Called, Rewritten});
  std::string Error;
  EXPECT_FALSE(validateSourceCallReturnReads(Func, callSlotImage(), Error));
  EXPECT_NE(Error.find("load at 0x100D observes"), std::string::npos) << Error;
  std::vector<MedCallReturnRead> Deferred;
  EXPECT_TRUE(validateSourceCallReturnReads(
      Func, callSlotImage(), Error, limits::ir::kSourceCallReturnReadWork,
      nullptr, nullptr, &Deferred))
      << Error;
  std::vector<va_t> Loads;
  for (const MedCallReturnRead &Read : Deferred)
    Loads.push_back(Read.Load);
  std::sort(Loads.begin(), Loads.end());
  EXPECT_EQ(Loads, (std::vector<va_t>{0x100d, 0x1010}));
  // Without the rewrite, the third is recorded as well.
  Func.Blocks[2].Ops.erase(Func.Blocks[2].Ops.begin());
  Func.Blocks[2].Ops.insert(Func.Blocks[2].Ops.begin(), Call);
  Deferred.clear();
  EXPECT_TRUE(validateSourceCallReturnReads(
      Func, callSlotImage(), Error, limits::ir::kSourceCallReturnReadWork,
      nullptr, nullptr, &Deferred))
      << Error;
  EXPECT_EQ(Deferred.size(), 3u);
}

/// GCC's `sub rsp, 8; push arg; call; pop rax; pop rdx` stack-argument
/// cleanup in MedIR: the second pop reads padding an earlier CALL's return
/// address was written to, into RDX, which only a join then carries on to a
/// call that does not take it.
MedFunc poppedArgumentPadding() {
  MedFunc Func;
  Func.Entry = 0x1000;
  Func.Name = "popped_padding";
  Func.CC = CallingConv::SysV_AMD64;
  Func.FrameSize = 40;
  const auto RDX = [](int Version) { return reg(40, x86reg::RDX, Version); };
  const auto RDI = [](int Version) { return reg(41, x86reg::RDI, Version); };
  MedBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = Func.Entry;
  Entry.Succs = {1};
  Entry.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
               op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(32, 8)}),
               op(NdOp::INT_SUB, temp(20), {sp(1), MedVar::makeConst(8, 8)}),
               op(NdOp::CALL, temp(21), {MedVar::makeConst(0x2000, 8)}),
               op(NdOp::LOAD, temp(22), {temp(20)}),
               op(NdOp::COPY, RDX(1), {temp(22)}),
               op(NdOp::BRANCH, none(), {MedVar::makeConst(0x1020, 8)})};
  Entry.Ops[3].Addr = 0x1008;
  Entry.Ops[4].Addr = 0x100d;
  Entry.Ops[4].OriginSeq = 7;
  Entry.Ops[5].Addr = 0x100d;
  Entry.Ops[5].OriginSeq = 8;
  MedBlock Join;
  Join.Id = 1;
  Join.StartAddr = 0x1020;
  Join.Preds = {0};
  PhiNode Carried;
  Carried.Output = RDX(2);
  Carried.Args = {{0, RDX(1)}};
  Join.Phis.push_back(std::move(Carried));
  Join.Ops = {op(NdOp::COPY, RDI(1), {MedVar::makeConst(5, 8)}),
              op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 8), RDI(1)}),
              op(NdOp::RETURN, none(), {})};
  Join.Ops[1].Addr = 0x1028;
  Func.Blocks = {std::move(Entry), std::move(Join)};
  MedCallInfo Call;
  Call.BlockId = 1;
  Call.OpIdx = 1;
  Call.TargetAddr = 0x3000;
  Call.Args = {RDI(1)};
  Func.CallInfos.push_back(std::move(Call));
  Func.CallReturnReads = {{0x100d, 7, "observed padding"}};
  return Func;
}

TEST(SourceCallReturnReads, ACleanupPopObservedByNothingIsNotRefused) {
  auto Func = poppedArgumentPadding();
  Func.CallReturnReads.clear();
  std::string Error;
  EXPECT_TRUE(validateSourceCallReturnReads(
      Func, callSlotImage(), Error, limits::ir::kSourceCallReturnReadWork,
      nullptr, nullptr, &Func.CallReturnReads))
      << Error;
  ASSERT_EQ(Func.CallReturnReads.size(), 1u);
  EXPECT_TRUE(validateObservedCallReturnReads(Func, callSlotImage(), Error))
      << Error;
  EXPECT_TRUE(Error.empty());
}

TEST(SourceCallReturnReads, SettledReadersCallsAndReturnsDecideObservation) {
  const auto RDX = [](int Version) { return reg(40, x86reg::RDX, Version); };
  const uint32_t KeepsRDX = 1u << *gprFamilyOf(Arch::X64, x86reg::RDX);
  for (unsigned Mode = 0; Mode != 21; ++Mode) {
    SCOPED_TRACE(Mode);
    auto Func = poppedArgumentPadding();
    auto &Join = Func.Blocks[1];
    auto &Call = Join.Ops[1];
    bool Observed = false;
    // What the diagnostic names as the observer.
    std::string Because;
    // What each callee of this run is passed, by entry, when known.
    std::map<va_t, unsigned> Arity;
    size_t Work = limits::ir::kSourceCallReturnReadWork;
    switch (Mode) {
    case 1: // the function returns what was loaded
      Join.Ops[2].addInput(temp(22));
      Observed = true;
      break;
    case 2: // the settled call passes it
      Func.CallInfos[0].Args.push_back(RDX(2));
      Observed = true;
      Because = "the call at 0x1028 takes the value as an argument";
      break;
    case 3: // no settled arguments: the call may still read RDX
      Func.CallInfos.clear();
      Observed = true;
      Because = "the call at 0x1028, whose arguments are not settled, may "
                "read the value in ";
      break;
    case 4: // RDX survives the call, but a single result never reads it
      Call.CallPreservedGPRs = KeepsRDX;
      break;
    case 5: // ... unless RDX is half of the returned pair
      Call.CallPreservedGPRs = KeepsRDX;
      Func.MultiReturn = {{x86reg::RAX, 8, false}, {x86reg::RDX, 8, false}};
      Observed = true;
      break;
    case 6:  // the join's register is used before the call
    case 17: // a copy of it that nothing reads only moves it
      Join.Ops.insert(
          Join.Ops.begin(),
          Mode == 6
              ? op(NdOp::INT_ADD, temp(23), {RDX(2), MedVar::makeConst(1, 8)})
              : op(NdOp::COPY, reg(42, x86reg::RSI, 1), {RDX(2)}));
      Func.CallInfos[0].OpIdx = 2;
      Observed = Mode == 6;
      break;
    case 7: // no surviving operation performs the load
      Func.Blocks[0].Ops[4].Dead = true;
      break;
    case 8: // an unfinished proof cannot clear the load
      Work = 0;
      Observed = true;
      break;
    case 9: // an exception may leave with RDX still holding the value
      Join.ExceptionalSuccs.push_back(ExceptionalEdge{});
      Observed = true;
      Because = "an exception may leave 0x1020 with the value in ";
      break;
    case 10: // a complete overwrite ends RDX's copy before an unsettled call
      Func.CallInfos.clear();
      Join.Ops.insert(Join.Ops.begin(),
                      op(NdOp::COPY, RDX(3), {MedVar::makeConst(0, 8)}));
      break;
    case 11: // a partial overwrite does not
      Func.CallInfos.clear();
      Join.Ops.insert(Join.Ops.begin(), op(NdOp::COPY, reg(43, x86reg::RDX, 4),
                                           {MedVar::makeConst(0, 4)}));
      Join.Ops[0].Output.Size = 4;
      Observed = true;
      break;
    case 12: // System V publishes a summarized callee's registers instead
      Func.CallInfos.clear();
      Call.CalleeRegisterArgs = 1;
      break;
    case 13: // EDX only views the loaded bytes
    case 14: // ... which an operation then uses
      Func.Blocks[0].Ops.insert(Func.Blocks[0].Ops.begin() + 6,
                                op(NdOp::SUBBYTES, reg(44, x86reg::RDX, 1),
                                   {temp(22), MedVar::makeConst(0, 4)}));
      Func.Blocks[0].Ops[6].Output.Size = 4;
      if (Mode == 14) {
        Func.Blocks[0].Ops.insert(
            Func.Blocks[0].Ops.begin() + 7,
            op(NdOp::INT_ADD, temp(23),
               {Func.Blocks[0].Ops[6].Output, MedVar::makeConst(1, 4)}));
        Func.Blocks[0].Ops[7].Addr = 0x100f;
        Observed = true;
        Because = "the operation at 0x100F uses the value";
      }
      break;
    case 15: // another version of RDX is another value
    case 16: // another variable over RDX's bytes may view it
      Join.Ops.insert(Join.Ops.begin(),
                      op(NdOp::STORE, none(),
                         {Mode == 15 ? RDX(0) : reg(45, x86reg::RDX, 1),
                          MedVar::makeConst(1, 8)}));
      Join.Ops[0].Addr = 0x1022;
      Func.CallInfos[0].OpIdx = 2;
      Observed = Mode == 16;
      if (Observed)
        Because = "the operation at 0x1022 reads ";
      break;
    case 18: // a callee of this run taking two integer arguments: RDX is none
    case 19: // ... or three: RDX, the third, is one
    case 20: // a bound for another function says nothing of this callee
      Func.CallInfos.clear();
      Arity = {{Mode == 20 ? 0x4000 : 0x3000, Mode == 19 ? 3u : 2u}};
      Observed = Mode != 18;
      Because = Mode == 19 ? "the call at 0x1028 passes 3 integer arguments, "
                             "the value in "
                           : "the call at 0x1028, whose arguments are not "
                             "settled, may read the value in ";
      break;
    default:
      break;
    }
    std::string Error;
    EXPECT_EQ(validateObservedCallReturnReads(Func, callSlotImage(), Error,
                                              Work, &Arity),
              !Observed)
        << Error;
    if (Observed) {
      EXPECT_EQ(Error.rfind("observed padding; ", 0), 0u) << Error;
      EXPECT_EQ(Error.find("work budget") != std::string::npos, Mode == 8)
          << Error;
      EXPECT_NE(Error.find(Because), std::string::npos) << Error;
    }
  }
}

TEST(SourceCallReturnReads, NarrowTargetsReturnTheSecondIntegerRegister) {
  // RDX itself reaches the RETURN.
  auto Func = poppedArgumentPadding();
  Func.Blocks[1].Ops.erase(Func.Blocks[1].Ops.begin() + 1);
  Func.CallInfos.clear();
  auto Image = callSlotImage();
  std::string Error;
  // A 64-bit target returns a register pair only as MultiReturn.
  EXPECT_TRUE(validateObservedCallReturnReads(Func, Image, Error)) << Error;
  // An i386 register pair returns a 64-bit result in EDX:EAX.
  Image.Arch = Arch::X86;
  EXPECT_FALSE(validateObservedCallReturnReads(Func, Image, Error));
}

TEST(SourceFrameBorrows, OnlyImmutableWideFormatsBoundOutgoingWords) {
  enum class Shape {
    Plain,
    Percent,
    Width,
    Precision,
    StarPair,
    Prototype,
    Overlap,
    Partial,
    Float,
    Mutated,
    Other,
    Scalar,
    Writeable,
    Truncated,
    Fixed,
    Word,
    Relocated
  };
  for (auto S : {Shape::Plain, Shape::Percent, Shape::Width, Shape::Partial,
                 Shape::Float, Shape::Mutated, Shape::Other, Shape::Scalar,
                 Shape::Writeable, Shape::Truncated, Shape::Fixed, Shape::Word,
                 Shape::Relocated, Shape::Precision, Shape::StarPair,
                 Shape::Prototype, Shape::Overlap}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    auto &Text = Image.Segments.emplace_back();
    Text.VA = 0x5000;
    Text.Flags = SegmentFlags::Readable;
    if (S == Shape::Writeable)
      Text.Flags = Text.Flags | SegmentFlags::Writable;
    const std::string Format = S == Shape::Percent     ? "%% %u"
                               : S == Shape::Width     ? "%*u"
                               : S == Shape::Precision ? "%.*s"
                               : S == Shape::StarPair  ? "%*.*s"
                               : S == Shape::Partial   ? "%d%"
                               : S == Shape::Float     ? "%g"
                                                       : "%u";
    for (char C : Format) {
      Text.Data.push_back(C);
      Text.Data.push_back(0);
    }
    if (S != Shape::Truncated)
      Text.Data.insert(Text.Data.end(), {0, 0});
    Text.Size = Text.FileSz = Text.Data.size();
    auto &Sec = Image.Sections.emplace_back();
    Sec.VA = Text.VA;
    Sec.Flags = Text.Flags;
    Sec.Size = Sec.FileSz = Text.Size;
    if (S == Shape::Mutated)
      Image.BytePatchRanges.emplace_back(Text.VA + 1, 1);
    if (S == Shape::Relocated)
      Image.DataPtrRelocSlots.insert(Text.VA - 1);
    if (S == Shape::Overlap)
      Image.Sections.push_back(Sec);
    Image.Imports.push_back({S == Shape::Other ? "other.dll" : "ntoskrnl.exe",
                             "_snwprintf", 0, 0x6200});
    std::vector<MedFunc> Funcs(1);
    auto &F = Funcs.front();
    F.Entry = 0x1000;
    auto &Block = F.Blocks.emplace_back();
    Block.Id = 0;
    Block.StartAddr = F.Entry;
    auto &Call = F.CallInfos.emplace_back();
    const auto Word = [](uint64_t N) { return MedVar::makeConst(N, 8); };
    const auto Address = MedVar::makeConst(
        Text.VA, 8,
        S == Shape::Scalar ? ConstantAddressProvenance::Scalar
                           : ConstantAddressProvenance::Address);
    Call.BlockId = 0;
    Call.OpIdx = 0;
    Call.TargetAddr = 0x6200;
    Call.IntegerRegisterArgCount = 4;
    Call.VarArgFixedCount = S == Shape::Fixed ? -1 : 3;
    Call.ArgumentsFromPrototype = S == Shape::Prototype;
    Call.Args = {temp(1),
                 Word(32),
                 Address,
                 Word(42),
                 Word(S == Shape::Word || S == Shape::Width ? 19 : 0),
                 Word(0)};
    Call.ArgReadBytes.assign(6, 8);
    Call.StackArgumentSlotBytes = 8;
    Call.StackArgumentOffsets = {32, 40};
    Block.Ops.push_back(op(NdOp::CALL, none(), {Word(Call.TargetAddr)}));
    med_calling_conv_detail::boundSourcePrintCalls(Image, Funcs);
    const size_t Expected = S == Shape::Plain || S == Shape::Percent     ? 4
                            : S == Shape::Width || S == Shape::Precision ? 5
                                                                         : 6;
    EXPECT_EQ(Call.Args.size(), Expected);
    EXPECT_EQ(Call.ArgReadBytes.size(), Expected);
    EXPECT_EQ(Call.StackArgumentOffsets.size(), Expected - 4);
    EXPECT_EQ(Call.IntegerRegisterArgCount, 4);
    if (S == Shape::Width || S == Shape::Word)
      EXPECT_EQ(Call.Args.at(4), Word(19));
  }
}

TEST(SourceFrameBorrows, AccountForEveryViewOfABorrowedArgument) {
  enum class Case {
    Seed,
    Unseeded,
    Narrow,
    Negative,
    Double,
    Join,
    Stack,
    RawReload,
    Unbound,
    MissingBody,
    Indirect,
    Moving,
    ImportSlot,
    DataAsCode
  };
  const auto Word = [](uint64_t N) { return MedVar::makeConst(N, 8); };
  for (const auto Which :
       {Case::Seed, Case::Unseeded, Case::Narrow, Case::Negative, Case::Double,
        Case::Join, Case::Stack, Case::RawReload, Case::Unbound,
        Case::MissingBody, Case::Indirect, Case::Moving, Case::ImportSlot,
        Case::DataAsCode}) {
    SCOPED_TRACE(int(Which));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits64;
    MedFunc F, Body;
    F.Entry = 0x1000;
    Body.Entry = 0x2000;
    F.CC = Body.CC = CallingConv::Win64;
    F.FrameSize = 88;
    const auto Slot = temp(11), Object = temp(12);
    const bool Stack = Which == Case::Stack || Which == Case::RawReload ||
                       Which == Case::Unbound;
    auto &B = F.Blocks.emplace_back();
    B.StartAddr = F.Entry;
    B.Id = 0;
    auto &C = F.CallInfos.emplace_back();
    C.BlockId = B.Id;
    C.TargetAddr = Body.Entry;
    C.Args = {Stack ? Word(9) : Object, Word(2), Word(3), Word(4),
              Stack ? Object : Word(5)};
    B.Ops = {op(NdOp::INT_SUB, sp(1), {sp(0), Word(F.FrameSize)}),
             op(NdOp::INT_ADD, Slot, {sp(1), Word(32)}),
             op(NdOp::INT_ADD, Object, {sp(1), Word(48)}),
             op(NdOp::STORE, none(), {Slot, C.Args.back()})};
    C.OpIdx = B.Ops.size();
    auto Call =
        op(NdOp::CALL, none(),
           {Word(Body.Entry), C.Args[0], C.Args[1], C.Args[2], C.Args[3]});
    Call.CalleeRegisterArgs = 4;
    Call.CalleeStackArgs = 5;
    Call.CalleeVectorArgs = 0;
    if (Which == Case::ImportSlot) {
      C.IsIndirect = true;
      Call.Opcode = NdOp::INDIR_CALL;
    } else if (Which == Case::Indirect) {
      C.IsIndirect = true;
      C.TargetAddr = 0;
      Call.Opcode = NdOp::INDIR_CALL;
      Call.Inputs[0] = rbx(0);
    }
    // Even a forward read can hit the argument if the caller moves the
    // base. The other cases place the borrowed object strictly above it.
    if (Which == Case::Moving)
      B.Ops[2].Inputs[1] = rcx(0);
    B.Ops.push_back(Call);
    B.Ops.push_back(op(NdOp::RETURN, none(), {}));

    auto &Entry = Body.Blocks.emplace_back();
    Entry.StartAddr = Body.Entry;
    Entry.Id = 0;
    Body.Params.resize(C.Args.size());
    auto &P = Body.Params[Stack ? 4 : 0];
    P = rcx(0);
    P.Kind = MedVar::Param;
    if (Stack) {
      P.Id = 4;
      P.RegOff = kNoParamReg;
    } else if (Which != Case::Unseeded) {
      Entry.Ops.push_back(op(NdOp::COPY, rcx(1), {rcx(0)}));
    }
    auto Base = Stack ? P : rcx(1);
    if (Which == Case::Narrow)
      Base.Size = 4;
    if (Which == Case::Unbound)
      ++Base.Id;
    const auto Offset = Word(Which == Case::Negative ? uint64_t(-16) : 1);
    Entry.Ops.push_back(op(NdOp::INT_ADD, temp(20), {Offset, Base}));
    Entry.Ops.push_back(op(NdOp::LOAD, temp(21), {temp(20)}));
    if (Which == Case::Double)
      Entry.Ops.push_back(op(NdOp::INT_ADD, temp(22), {Base, Base}));
    if (Which == Case::Join) {
      auto &Phi = Entry.Phis.emplace_back();
      Phi.Output = temp(23);
      Phi.Args.emplace_back(0, Base);
    }
    if (Which == Case::RawReload) {
      // An independent, unprojected reload can recover the same pointer.
      const auto Layout =
          getTargetRegInfo(Image.Arch).integerArgumentLayout(Image.Format);
      Entry.Ops.push_back(
          op(NdOp::INT_ADD, temp(24), {sp(0), Word(Layout.EntryStackBase)}));
      Entry.Ops.push_back(op(NdOp::LOAD, temp(25), {temp(24)}));
      Entry.Ops.push_back(op(NdOp::INT_SUB, temp(26), {temp(25), Word(16)}));
      Entry.Ops.push_back(op(NdOp::LOAD, temp(27), {temp(26)}));
    }
    Entry.Ops.push_back(op(NdOp::RETURN, none(), {temp(21)}));
    C.StackArgumentsCounted = true;
    std::map<va_t, const MedFunc *> Callees;
    if (Which == Case::ImportSlot || Which == Case::DataAsCode)
      Image.Imports = {{"example.dll", "consume", 0, Body.Entry}};
    else if (Which != Case::MissingBody && Which != Case::Indirect)
      Callees.emplace(Body.Entry, &Body);
    const auto Borrows = collectFrameBorrows(F, Image, Callees);
    const bool Forward = Which == Case::Seed || Which == Case::Stack ||
                         Which == Case::ImportSlot;
    ASSERT_EQ(Borrows.size(), 1u);
    EXPECT_EQ(Borrows.front() == FrameBorrow::Forward ||
                  Borrows.front() == FrameBorrow::Import,
              Forward);
    ASSERT_TRUE(settleFrameRegions(F, {}, Image, {}, Borrows));
    EXPECT_EQ(B.Ops[3].PrologueSave, Forward);
  }
}

TEST(SourceFrameBorrows, OnlyUnreadPrivateArgumentWordsDisappear) {
  enum class Use {
    Bound,
    Input,
    SavedInput,
    SavedOther,
    PartialStore,
    OverwrittenByCall,
    BelowCallSP,
    DifferentBlock,
    Unbound,
    Alias,
    Reload,
    UserPrototype,
    UnknownCall,
    Handler,
    Aligned,
    Overlaid
  };
  for (Use Case : {Use::Bound, Use::Input, Use::SavedInput, Use::SavedOther,
                   Use::PartialStore, Use::OverwrittenByCall, Use::BelowCallSP,
                   Use::DifferentBlock, Use::Unbound, Use::Alias, Use::Reload,
                   Use::UserPrototype, Use::UnknownCall, Use::Handler,
                   Use::Aligned, Use::Overlaid}) {
    SCOPED_TRACE(static_cast<int>(Case));
    BinaryImage Image;
    Image.Arch = Arch::X86;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::COFF;
    Image.Imports.push_back({"ntdll.dll", "RtlZeroMemory", 0, 0x2000});
    MedFunc F;
    F.Entry = 0x1000;
    F.FrameSize = 16;
    F.Blocks.reserve(2);
    auto &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.StartAddr = F.Entry;
    const auto Narrow = [](MedVar V) {
      V.TheArch = Arch::X86;
      V.Size = 4;
      return V;
    };
    const auto Word = [](unsigned I) { return MedVar::makeConst(I, 4); };
    const auto Base = Narrow(sp(1));
    const auto SizeSlot = Narrow(temp(10));
    const auto Local = Narrow(temp(11));
    const auto Length = Word(Case == Use::OverwrittenByCall ? 5 : 2);
    B.Ops = {
        op(NdOp::COPY, Narrow(sp(0)), {Narrow(sp(0))}),
        op(NdOp::INT_SUB, Base, {Narrow(sp(0)), Word(16)}),
        op(NdOp::INT_ADD, SizeSlot, {Base, Word(4)}),
        op(NdOp::INT_ADD, Local, {Base, Word(Case == Use::Alias ? 3 : 8)}),
        op(NdOp::STORE, none(), {Local, Word(0)}),
        op(NdOp::STORE, none(), {SizeSlot, Length}),
        op(NdOp::STORE, none(), {Base, Local}),
        op(NdOp::CALL, none(), {Word(0x2000), Local, Length}),
        op(NdOp::LOAD, Narrow(temp(12)), {Case == Use::Reload ? Base : Local}),
        op(NdOp::RETURN, none(), {Narrow(temp(12))})};
    auto &C = F.CallInfos.emplace_back();
    C.BlockId = B.Id;
    C.OpIdx = 7;
    C.Args = {Local, Length};
    C.TargetAddr = 0x2000;
    C.ArgumentsFromPrototype = true;
    C.StackArgumentSlotBytes = 4;
    C.StackArgumentOffsets = {0, 4};
    const bool Saved = Case == Use::SavedInput || Case == Use::SavedOther ||
                       Case == Use::PartialStore ||
                       Case == Use::OverwrittenByCall ||
                       Case == Use::BelowCallSP || Case == Use::DifferentBlock;
    if (Case == Use::Input || Case == Use::Unbound || Saved) {
      auto Input = Narrow(temp(0));
      Input.Kind = MedVar::Param;
      Input.SSAVer = 0;
      Input.RegOff = kNoParamReg;
      if (Case != Use::Unbound && Case != Use::SavedOther)
        F.Params = {Input};
      if (Saved) {
        // A later load through the spilled argument, not a load of
        // the call setup. A single modified byte invalidates the proof.
        const auto Slot = Narrow(temp(13));
        const auto Pointer = Narrow(temp(14));
        const auto Address = Narrow(temp(15));
        const bool Below = Case == Use::BelowCallSP;
        if (Below)
          F.FrameSize = 20;
        B.Ops.insert(B.Ops.begin() + 4,
                     {op(Below ? NdOp::INT_SUB : NdOp::INT_ADD, Slot,
                         {Base, Word(Below ? 4 : 12)}),
                      op(NdOp::STORE, none(), {Slot, Input})});
        C.OpIdx += 2;
        if (Case == Use::PartialStore) {
          const auto Last = Narrow(temp(16));
          B.Ops.insert(
              B.Ops.begin() + 6,
              {op(NdOp::INT_ADD, Last, {Slot, Word(3)}),
               op(NdOp::STORE, none(), {Last, MedVar::makeConst(0, 1)})});
          C.OpIdx += 2;
        }
        if (Case == Use::DifferentBlock) {
          B.Succs = {1};
          auto &Next = F.Blocks.emplace_back();
          Next.Id = 1;
          Next.Preds = {0};
          Next.Ops.push_back(B.Ops.back());
          B.Ops.pop_back();
        }
        auto &Ops = F.Blocks.back().Ops;
        Ops.insert(Ops.end() - 1,
                   {op(NdOp::LOAD, Pointer, {Slot}),
                    op(NdOp::INT_ADD, Address, {Pointer, Word(4)}),
                    op(NdOp::LOAD, Narrow(temp(17)), {Address})});
      } else {
        B.Ops.insert(B.Ops.begin() + 4,
                     op(NdOp::LOAD, Narrow(temp(15)), {Input}));
        B.Ops[5].Inputs[1] = Narrow(temp(15));
        ++C.OpIdx;
      }
    }
    const bool Realigned = Case == Use::Aligned || Case == Use::Overlaid;
    if (Realigned) {
      F.FrameSize = 24;
      B.Ops[1].Inputs[0] = Narrow(sp(2));
      B.Ops.insert(B.Ops.begin() + 1, op(NdOp::INT_AND, Narrow(sp(2)),
                                         {Narrow(sp(0)), Word(0xfffffff8)}));
      ++C.OpIdx;
      if (Case == Use::Overlaid) {
        // An independent entry-relative read aliases a different argument
        // depending on whether the mask lowered ESP by zero or four bytes.
        B.Ops.insert(B.Ops.end() - 1, op(NdOp::INT_SUB, Narrow(temp(13)),
                                         {Narrow(sp(0)), Word(16)}));
        B.Ops.insert(B.Ops.end() - 1,
                     op(NdOp::LOAD, Narrow(temp(14)), {Narrow(temp(13))}));
      }
    }
    if (Case == Use::UnknownCall)
      B.Ops.insert(B.Ops.end() - 1, op(NdOp::CALL, none(), {Word(0x3000)}));
    if (Case == Use::Handler)
      B.ExceptionalSuccs.emplace_back(1, 0x3000);
    std::set<va_t> Overrides;
    if (Case == Use::UserPrototype)
      Overrides.insert(C.TargetAddr);
    markUnreadStackArgumentStores(F, Image, Overrides);
    const bool Hidden = Case == Use::Bound || Case == Use::Aligned ||
                        Case == Use::Input || Case == Use::SavedInput;
    if (Saved)
      EXPECT_FALSE(B.Ops[5].PrologueSave);
    EXPECT_FALSE(B.Ops[C.OpIdx - 3].PrologueSave);
    EXPECT_EQ(B.Ops[C.OpIdx - 2].PrologueSave, Hidden);
    EXPECT_EQ(B.Ops[C.OpIdx - 1].PrologueSave, Hidden);
  }
}

TEST(SourceFrameBorrows, ReadExtentsAndEscapesBoundPrivateStoreRemoval) {
  for (unsigned Case = 0; Case != 52; ++Case) {
    SCOPED_TRACE(Case);
    MedFunc Caller;
    Caller.Entry = 0x1000;
    Caller.CC = CallingConv::Win64;
    Caller.FrameSize = 0x38;
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = Caller.Entry;
    auto Word = temp(20);
    Word.Size = 4;
    Block.Ops = {
        op(NdOp::COPY, sp(0), {sp(0)}),
        op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(0x38, 8)}),
        op(NdOp::INT_ADD, temp(10), {sp(1), MedVar::makeConst(0x20, 8)}),
        op(NdOp::INT_ADD, temp(11), {sp(1), MedVar::makeConst(0x24, 8)}),
        op(NdOp::STORE, none(),
           {temp(10), MedVar::makeUnspecified(4, Arch::X64)}),
        op(NdOp::STORE, none(), {temp(11), MedVar::makeConst(37, 4)}),
        op(NdOp::CALL, Word, {MedVar::makeConst(0x2000, 8), temp(11)}),
        op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(0x38, 8)}),
        op(NdOp::RETURN, none(), {Word})};
    Block.Ops[6].CalleeRegisterArgs = 1;
    Block.Ops[6].CalleeStackArgs = 0;
    Block.Ops[6].CalleeVectorArgs = 0;
    Caller.Blocks.push_back(std::move(Block));
    MedCallInfo Call;
    Call.BlockId = 0;
    Call.OpIdx = 6;
    Call.TargetAddr = 0x2000;
    Call.Args = {temp(11)};
    Caller.CallInfos.push_back(Call);

    MedFunc Callee;
    Callee.Entry = Call.TargetAddr;
    Callee.CC = CallingConv::Win64;
    Callee.Params = {rcx(0)};
    MedBlock Body;
    Body.Id = 0;
    Body.StartAddr = Callee.Entry;
    Body.Ops = {op(NdOp::COPY, rcx(0), {rcx(0)}),
                op(NdOp::LOAD, Word, {rcx(0)}),
                op(NdOp::RETURN, none(), {Word})};
    if (Case == 1 || Case == 2) {
      Body.Ops.insert(
          Body.Ops.begin() + 1,
          op(NdOp::INT_SUB, temp(30), {rcx(0), MedVar::makeConst(4, 8)}));
      Body.Ops[2].Inputs[0] = temp(30);
      if (Case == 2)
        Body.Ops[2].Output.Size = 8;
    } else if (Case == 3) {
      Body.Ops.back().Inputs[0] = rcx(0);
    } else if (Case == 4) {
      Body.Ops.insert(
          Body.Ops.begin() + 1,
          op(NdOp::STORE, none(), {MedVar::makeConst(0x3000, 8), rcx(0)}));
    } else if (Case == 5) {
      auto Narrow = temp(30);
      Narrow.Size = 4;
      Body.Ops.insert(
          Body.Ops.begin() + 1,
          op(NdOp::SUBBYTES, Narrow, {rcx(0), MedVar::makeConst(0, 4)}));
      Body.Ops.insert(
          Body.Ops.begin() + 2,
          op(NdOp::STORE, none(), {MedVar::makeConst(0x3000, 8), Narrow}));
    } else if (Case == 6) {
      Body.ExceptionalSuccs.emplace_back();
    } else if (Case == 7) {
      Callee.SkippedSSA = true;
    } else if (Case == 8) {
      Caller.CallInfos[0].IsIndirect = true;
    } else if (Case == 10) {
      Body.Ops[1].Inputs[0] = reg(8, x86reg::RDX, 0);
    } else if (Case == 9) {
      Body.Ops.insert(Body.Ops.begin() + 1,
                      op(NdOp::INDIR_CALL, temp(30), {rcx(0)}));
    }
    if (Case == 13) {
      Body.Ops[1].Output = reg(9, x86reg::RAX, 0);
      Body.Ops[1].Output.Size = 4;
      Body.Ops.back().Inputs[0] = Body.Ops[1].Output;
    }
    if (Case == 14 || Case == 15) {
      // A narrow non-argument carrier can still disclose pointer bits.
      // AH is not the low slice of its family; a scalar XMM lane is not a GPR.
      auto Input = reg(40, Case == 14 ? x86reg::RAX + 1 : x86reg::XMM0, 0);
      Input.Size = Case == 14 ? 1 : 4;
      Body.Ops.insert(
          Body.Ops.begin() + 1,
          op(NdOp::STORE, none(), {MedVar::makeConst(0x3000, 8), Input}));
    }
    if (Case == 16)
      Callee.EntryKind = StackEntryKind::ProcessEntry;
    if (Case == 17)
      Body.Ops.back().Inputs[0] = sp(0);
    if (Case == 18)
      Body.Ops.insert(
          Body.Ops.begin() + 1,
          op(NdOp::STORE, none(), {MedVar::makeConst(0x3000, 8), sp(0)}));
    if (Case == 19) {
      Body.Ops.insert(
          Body.Ops.begin() + 1,
          op(NdOp::INT_ADD, temp(30), {sp(0), MedVar::makeConst(0x28, 8)}));
      Body.Ops[2].Inputs[0] = temp(30);
    }
    if (Case == 20 || Case == 21) {
      Caller.CallInfos[0].IsIndirect = true;
      Caller.CallInfos[0].Args.clear();
      auto &Invoke = Caller.Blocks[0].Ops[6];
      Invoke.Opcode = NdOp::INDIR_CALL;
      Invoke.CalleeRegisterArgs = 0;
      Invoke.NumInputs = 1;
      if (Case == 21) {
        Invoke.Output = none();
        Caller.Blocks[0].Ops.back().Inputs[0] = MedVar::makeConst(37, 4);
      }
    }
    if (Case == 11)
      Caller.Blocks[0].Ops[2].Inputs[1] = MedVar::makeConst(0x18, 8);
    if (Case == 12)
      Callee.SourceParametersBound = true;
    Callee.Blocks.push_back(std::move(Body));
    std::vector<MedFunc> Relays;
    std::map<va_t, const MedFunc *> Callees;
    if (Case >= 22) {
      const unsigned Depth =
          Case >= 50 ? limits::ir::kSourceFrameBorrowCallDepth + (Case - 50)
                     : (Case == 24 ? 3 : 2);
      Relays.reserve(Depth - 1);
      for (unsigned I = 0; I + 1 < Depth; ++I) {
        auto &Relay = Relays.emplace_back();
        Relay.Entry = 0x2000 + I * 0x100;
        Relay.CC = CallingConv::Win64;
        Relay.Params = {rcx(0)};
        Relay.FrameSize = 0x28;
        MedBlock Forward;
        Forward.Id = 0;
        Forward.StartAddr = Relay.Entry;
        Forward.Ops = {
            op(NdOp::COPY, sp(0), {sp(0)}),
            op(NdOp::COPY, rcx(0), {rcx(0)}),
            op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(0x28, 8)}),
            op(NdOp::CALL, Word,
               {MedVar::makeConst(Relay.Entry + 0x100, 8), rcx(0)}),
            op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(0x28, 8)}),
            op(NdOp::RETURN, none(), {Word})};
        Forward.Ops[3].CalleeRegisterArgs = 1;
        Forward.Ops[3].CalleeStackArgs = 0;
        Forward.Ops[3].CalleeVectorArgs = 0;
        MedCallInfo Next;
        Next.BlockId = 0;
        Next.OpIdx = 3;
        Next.TargetAddr = Relay.Entry + 0x100;
        Next.Args = {rcx(0)};
        Relay.CallInfos = {Next};
        Relay.Blocks = {Forward};
      }
      Callee.Entry = 0x2000 + (Depth - 1) * 0x100;
      Callee.Blocks[0].StartAddr = Callee.Entry;
      auto &Leaf = Callee.Blocks[0];
      auto &First = Relays.front();
      if (Case == 23) {
        Leaf.Ops.insert(
            Leaf.Ops.begin() + 1,
            op(NdOp::INT_SUB, temp(30), {rcx(0), MedVar::makeConst(4, 8)}));
        Leaf.Ops[2].Inputs[0] = temp(30);
      }
      if (Case == 25 || Case == 47)
        Leaf.Ops[1].Inputs[0] =
            reg(30, Case == 25 ? x86reg::RAX : x86reg::RDX, 0);
      if (Case == 26) {
        Leaf.Ops.insert(
            Leaf.Ops.begin() + 1,
            op(NdOp::INT_ADD, temp(30), {sp(0), MedVar::makeConst(0x28, 8)}));
        Leaf.Ops[2].Inputs[0] = temp(30);
      }
      if (Case == 27 || Case == 28) {
        const va_t Target = Case == 27 ? 0x4000 : First.Entry;
        First.Blocks[0].Ops[3].Inputs[0] = MedVar::makeConst(Target, 8);
        First.CallInfos[0].TargetAddr = Target;
      }
      if (Case == 29)
        First.CallInfos[0].TargetAddr += 0x100;
      if (Case == 30 || Case == 42) {
        ExceptionFunction EH;
        EH.ParseStatus = ExceptionParseStatus::Complete;
        EH.Personality = Case == 30 ? ExceptionPersonality::GSHandlerCheck
                                    : ExceptionPersonality::None;
        Callee.ExceptionMetadata = EH;
      }
      if (Case == 31)
        First.Blocks[0].Ops[2].Inputs[0] = rcx(0);
      if (Case == 32)
        Callee.Blocks.clear();
      if (Case == 33)
        Callee.IsVariadic = true;
      if (Case == 34)
        Callee.IntegerArgumentRegisters = {x86reg::RDX};
      if (Case == 35)
        Callee.SourceParametersBound = true;
      if (Case == 36 || Case == 37) {
        First.CallInfos.clear();
        if (Case == 37)
          First.Blocks[0].Ops[3].NumInputs = 1;
      }
      if (Case == 38)
        Callee.Params.resize(5);
      if (Case == 39)
        First.CallInfos[0].OpIdx = 99;
      if (Case == 40)
        Leaf.Ops.insert(
            Leaf.Ops.begin() + 1,
            op(NdOp::STORE, none(), {MedVar::makeConst(0x4000, 8), rcx(0)}));
      if (Case == 41)
        Leaf.ExceptionalPreds.emplace_back();
      if (Case == 43)
        First.Blocks[0].Ops[3].IsTailCall = true;
      if (Case == 44)
        First.Blocks[0].Ops[3].CalleeVectorArgs = 1;
      if (Case == 45)
        First.CallInfos[0].OpIdx = 2;
      if (Case == 46)
        First.Blocks[0].Ops.back().Inputs[0] = rcx(0);
      if (Case == 48)
        Caller.Blocks[0].Ops[6].Opcode = NdOp::INDIR_CALL;
      if (Case == 49)
        Callee.Entry += 0x100;
      for (const auto &Relay : Relays)
        Callees.emplace(Relay.Entry, &Relay);
    }
    Callees.emplace(Callee.Entry, &Callee);
    markUnobservedBorrowedFrameStores(Caller, Arch::X64, BinaryFormat::COFF,
                                      Callees);
    EXPECT_EQ(Caller.Blocks[0].Ops[4].PrologueSave,
              Case == 0 || Case == 13 || Case == 22 || Case == 24 ||
                  Case == 36 || Case == 42 || Case == 50);
    EXPECT_FALSE(Caller.Blocks[0].Ops[5].PrologueSave);
    EXPECT_EQ(Caller.Blocks[0].Ops[6].Opcode,
              Case == 20 || Case == 21 || Case == 48 ? NdOp::INDIR_CALL
                                                     : NdOp::CALL);
  }
}

TEST(SourceFrameBorrows, ScalarStackArgumentsKeepTheirPhysicalReadExtent) {
  for (unsigned Case = 0; Case != 12; ++Case) {
    SCOPED_TRACE(Case);
    MedFunc Caller;
    Caller.Entry = 0x1000;
    Caller.CC = CallingConv::Win64;
    Caller.FrameSize = 0x38;
    MedBlock Entry;
    Entry.Id = 0;
    Entry.StartAddr = Caller.Entry;
    auto Byte = temp(20);
    Byte.Size = 1;
    Entry.Ops = {
        op(NdOp::COPY, sp(0), {sp(0)}),
        op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(0x38, 8)}),
        op(NdOp::INT_ADD, temp(10), {sp(1), MedVar::makeConst(0x28, 8)}),
        op(NdOp::STORE, none(),
           {temp(10), MedVar::makeUnspecified(8, Arch::X64)}),
        op(NdOp::STORE, none(), {temp(10), MedVar::makeConst(37, 1)}),
        op(NdOp::CALL, Byte, {MedVar::makeConst(0x2000, 8), temp(10)}),
        op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(0x38, 8)}),
        op(NdOp::RETURN, none(), {Byte})};
    Entry.Ops[5].CalleeRegisterArgs = 1;
    Entry.Ops[5].CalleeStackArgs = 0;
    Entry.Ops[5].CalleeVectorArgs = 0;
    Caller.Blocks = {Entry};
    MedCallInfo Invoke;
    Invoke.BlockId = 0;
    Invoke.OpIdx = 5;
    Invoke.TargetAddr = 0x2000;
    Invoke.Args = {temp(10)};
    Caller.CallInfos = {Invoke};

    MedFunc Reader;
    Reader.Entry = 0x2000;
    Reader.CC = CallingConv::Win64;
    Reader.FrameSize = 0x38;
    Reader.Params = {rcx(0)};
    MedBlock Body;
    Body.Id = 0;
    Body.StartAddr = Reader.Entry;
    Body.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
                op(NdOp::COPY, rcx(0), {rcx(0)}),
                op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(0x38, 8)}),
                op(NdOp::LOAD, Byte, {rcx(0)}),
                op(NdOp::CALL, temp(21), {MedVar::makeConst(0x3000, 8)}),
                op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(0x38, 8)}),
                op(NdOp::RETURN, none(), {Byte})};
    Body.Ops[4].CalleeRegisterArgs = 4;
    Body.Ops[4].CalleeStackArgs = 5;
    Body.Ops[4].CalleeVectorArgs = 0;
    if (Case == 1)
      Body.Ops[3].Output.Size = 8;
    if (Case == 3)
      Body.Ops[4].CalleeStackArgs = 0;
    Reader.Blocks = {Body};
    MedCallInfo Nested;
    Nested.BlockId = 0;
    Nested.OpIdx = 4;
    Nested.TargetAddr = 0x3000;
    Nested.Args.assign(5, MedVar::makeConst(0, 8));
    if (Case == 2)
      Nested.Args[4] =
          rcx(0); // A stack-passed borrow still needs its own proof.
    if (Case == 6)
      Nested.Args.pop_back();
    Reader.CallInfos = {Nested};
    if (Case >= 8) {
      Reader.CallInfos.clear();
      auto &Ops = Reader.Blocks[0].Ops;
      Ops[4].NumInputs = 5;
      Ops[4].Inputs.resize(5);
      for (unsigned I = 1; I < 5; ++I)
        Ops[4].Inputs[I] = MedVar::makeConst(0, 8);
      Ops.insert(Ops.begin() + 4,
                 op(NdOp::INT_ADD, temp(40),
                    {sp(1), MedVar::makeConst(Case == 11 ? 0x28 : 0x20, 8)}));
      if (Case != 10)
        Ops.insert(
            Ops.begin() + 5,
            op(NdOp::STORE, none(),
               {temp(40), Case == 9 ? rcx(0) : MedVar::makeConst(0, 8)}));
    }

    MedFunc Scalar;
    Scalar.Entry = 0x3000;
    Scalar.CC = CallingConv::Win64;
    auto Argument = temp(4);
    Argument.Kind = MedVar::Param;
    Argument.SSAVer = 0;
    Argument.RegOff = kNoParamReg;
    Scalar.Params.resize(5);
    Scalar.Params[4] = Argument;
    MedBlock Leaf;
    Leaf.Id = 0;
    Leaf.StartAddr = Scalar.Entry;
    Leaf.Ops = {op(NdOp::RETURN, none(), {Argument})};
    if (Case == 4 || Case == 5) {
      // Physical reads and source-bound parameter reads must agree on the
      // incoming stack extent. A sixth slot is outside this call's contract.
      const uint64_t Offset = Case == 4 ? 0x30 : 0x28;
      Leaf.Ops = {
          op(NdOp::COPY, sp(0), {sp(0)}),
          op(NdOp::INT_ADD, temp(30), {sp(0), MedVar::makeConst(Offset, 8)}),
          op(NdOp::LOAD, temp(31), {temp(30)}),
          op(NdOp::RETURN, none(), {temp(31)})};
    }
    if (Case == 7) {
      Argument.Id = 5;
      Scalar.Params.push_back(Argument);
      Leaf.Ops.back().Inputs[0] = Argument;
    }
    Scalar.Blocks = {Leaf};
    markUnobservedBorrowedFrameStores(
        Caller, Arch::X64, BinaryFormat::COFF,
        {{Reader.Entry, &Reader}, {Scalar.Entry, &Scalar}});
    EXPECT_EQ(Caller.Blocks[0].Ops[3].PrologueSave,
              Case == 0 || Case == 5 || Case == 8);
  }
}

TEST(SourceFrameBorrows, PartialOverwritesMustPrecedeEveryBorrowRead) {
  for (bool Home : {false, true})
    for (unsigned Case = 0; Case != 8; ++Case) {
      SCOPED_TRACE(Home);
      SCOPED_TRACE(Case);
      MedFunc Caller;
      Caller.Entry = 0x1000;
      Caller.CC = CallingConv::Win64;
      Caller.FrameSize = 0x38;
      auto Byte = temp(20);
      Byte.Size = 1;
      const int64_t Offset = Home ? 8 : -16;
      MedBlock Entry;
      Entry.Id = 0;
      Entry.StartAddr = Caller.Entry;
      Entry.Succs = Case == 3 ? std::vector<int>{1, 2} : std::vector<int>{1};
      Entry.Ops = {
          op(NdOp::COPY, sp(0), {sp(0)}),
          op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(0x38, 8)}),
          op(NdOp::INT_ADD, temp(10),
             {sp(0), MedVar::makeConst(uint64_t(Offset), 8)}),
          op(NdOp::STORE, none(), {temp(10), rcx(0)})};
      MedBlock Overwrite;
      Overwrite.Id = 1;
      Overwrite.StartAddr = 0x1010;
      Overwrite.Preds = {0};
      Overwrite.Succs = {2};
      Overwrite.Ops = {
          op(NdOp::STORE, none(), {temp(10), MedVar::makeConst(37, 1)})};
      Overwrite.Ops[0].Dead = Case == 4;
      Overwrite.Ops[0].PrologueSave = Case == 5;
      MedBlock Read;
      Read.Id = 2;
      Read.StartAddr = 0x1020;
      Read.Preds = Case == 3 ? std::vector<int>{0, 1} : std::vector<int>{1};
      Read.Ops = {
          op(NdOp::CALL, Byte, {MedVar::makeConst(0x2000, 8), temp(10)}),
          op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(0x38, 8)}),
          op(NdOp::RETURN, none(), {Byte})};
      Read.Ops[0].CalleeRegisterArgs = 1;
      Read.Ops[0].CalleeStackArgs = 0;
      Read.Ops[0].CalleeVectorArgs = 0;
      if (Case == 1) {
        Read.Ops.insert(Read.Ops.begin() + 1, Overwrite.Ops.front());
        Overwrite.Ops.clear();
      }
      Caller.Blocks = {Entry, Overwrite, Read};
      MedCallInfo Call;
      Call.BlockId = 2;
      Call.OpIdx = 0;
      Call.TargetAddr = 0x2000;
      Call.Args = {temp(10)};
      Call.IsIndirect = Case == 6;
      Caller.CallInfos = {Call};
      MedFunc Callee;
      Callee.Entry = Call.TargetAddr;
      Callee.CC = CallingConv::Win64;
      Callee.Params = {rcx(0)};
      MedBlock Body;
      Body.Id = 0;
      Body.StartAddr = Callee.Entry;
      Body.Ops = {op(NdOp::COPY, rcx(0), {rcx(0)}),
                  op(NdOp::LOAD, Byte, {rcx(0)}),
                  op(NdOp::RETURN, none(), {Byte})};
      if (Case == 2)
        Body.Ops[1].Output.Size = 8;
      if (Case == 7)
        Body.Ops.insert(
            Body.Ops.begin() + 1,
            op(NdOp::STORE, none(), {MedVar::makeConst(0x3000, 8), rcx(0)}));
      Callee.Blocks = {Body};
      markUnobservedBorrowedFrameStores(Caller, Arch::X64, BinaryFormat::COFF,
                                        {{Callee.Entry, &Callee}});
      EXPECT_EQ(Caller.Blocks[0].Ops[3].PrologueSave, Case == 0);
    }
}

TEST(SourceFrameBorrows, NullTestsDoNotObserveBorrowedContents) {
  for (unsigned Case = 0; Case != 27; ++Case) {
    SCOPED_TRACE(Case);
    MedFunc Caller;
    Caller.Entry = 0x1000;
    Caller.CC = CallingConv::Win64;
    Caller.FrameSize = 0x38;
    auto Condition = temp(20);
    Condition.Size = 1;
    if (Case == 22 || Case == 23) {
      Condition.Kind = MedVar::Flag;
      Condition.RegOff = Case == 22 ? x86reg::ZF : x86reg::RCX;
    }
    MedBlock Entry;
    Entry.Id = 0;
    Entry.StartAddr = Caller.Entry;
    Entry.Ops = {
        op(NdOp::COPY, sp(0), {sp(0)}),
        op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(0x38, 8)}),
        op(NdOp::INT_ADD, temp(10), {sp(1), MedVar::makeConst(0x20, 8)}),
        op(NdOp::STORE, none(), {temp(10), rcx(0)}),
        op(NdOp::CALL, Condition, {MedVar::makeConst(0x2000, 8), temp(10)}),
        op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(0x38, 8)}),
        op(NdOp::RETURN, none(), {Condition})};
    Entry.Ops[4].CalleeRegisterArgs = 1;
    Entry.Ops[4].CalleeStackArgs = 0;
    Entry.Ops[4].CalleeVectorArgs = 0;
    Caller.Blocks = {Entry};
    MedCallInfo Call;
    Call.BlockId = 0;
    Call.OpIdx = 4;
    Call.TargetAddr = 0x2000;
    Call.Args = {temp(10)};
    Caller.CallInfos = {Call};

    MedFunc Callee;
    Callee.Entry = Call.TargetAddr;
    Callee.CC = CallingConv::Win64;
    Callee.Params = {rcx(0)};
    MedBlock Body;
    Body.Id = 0;
    Body.StartAddr = Callee.Entry;
    Body.Ops = {op(NdOp::COPY, rcx(0), {rcx(0)}),
                op(Case & 1 ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL, Condition,
                   {rcx(0), MedVar::makeConst(
                                0, 8, ConstantAddressProvenance::Scalar)}),
                op(NdOp::STORE, none(), {rcx(0), MedVar::makeConst(37, 4)}),
                op(NdOp::RETURN, none(), {Condition})};
    if (Case == 2 || Case == 3)
      std::swap(Body.Ops[1].Inputs[0], Body.Ops[1].Inputs[1]);
    if (Case == 4) {
      // An address test never erases a real reader of the untouched suffix.
      Body.Ops.insert(Body.Ops.begin() + 3, op(NdOp::LOAD, temp(30), {rcx(0)}));
    }
    if (Case == 5)
      Body.Ops[1].Inputs[1] = MedVar::makeConst(0x1000, 8);
    if (Case == 6)
      Body.Ops[1].Inputs[1] = reg(30, x86reg::RDX, 0);
    if (Case == 7)
      Body.Ops[1].Inputs[0].Size = 4;
    if (Case == 8)
      Body.Ops[1].Inputs[1].Size = 4;
    if (Case == 9)
      Body.Ops[1].Output.Size = 8;
    if (Case == 10)
      Body.Ops[1].MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
    if (Case == 11)
      Body.Ops.insert(
          Body.Ops.begin() + 2,
          op(NdOp::STORE, none(), {MedVar::makeConst(0x3000, 8), rcx(0)}));
    if (Case == 12) {
      // An arbitrary affine pointer can wrap to null. The complete incoming
      // borrow, rather than an adjusted address, owns this narrow permission.
      Body.Ops.insert(
          Body.Ops.begin() + 1,
          op(NdOp::INT_ADD, temp(31), {rcx(0), MedVar::makeConst(1, 8)}));
      Body.Ops[2].Inputs[0] = temp(31);
    }
    if (Case == 13)
      Body.Ops[1].Inputs[1].Provenance = ConstantAddressProvenance::DataAddress;
    if (Case == 14)
      Body.Ops[1].Inputs[1].Provenance = ConstantAddressProvenance::Unknown;
    if (Case == 15)
      Body.Ops[1].IntrinsicOutputs.push_back(temp(32));
    if (Case == 16)
      Body.Ops[1].Output.Kind = MedVar::Stack;
    if ((Case >= 17 && Case < 22) || Case >= 24) {
      Body.Ops.insert(Body.Ops.begin() + 1,
                      op(Case == 18 ? NdOp::INT_OR : NdOp::INT_AND, temp(33),
                         {rcx(0), rcx(0)}));
      Body.Ops[2].Inputs[0] = temp(33);
      if (Case == 19)
        Body.Ops[1].Inputs[1] = reg(30, x86reg::RDX, 0);
      if (Case == 20)
        Body.Ops[1].Inputs[1].Size = 4;
      if (Case == 21)
        Body.Ops[1].IntrinsicOutputs.push_back(temp(32));
      if (Case == 24)
        Body.Ops[1].Output.Kind = MedVar::Stack;
      if (Case == 25)
        Body.Ops[1].Output.Id = -1;
      if (Case == 26)
        Body.Ops[1].Inputs[1].RegOff = x86reg::RDX;
    }
    Callee.Blocks = {Body};
    const auto Before = Callee.Blocks[0].Ops;
    markUnobservedBorrowedFrameStores(Caller, Arch::X64, BinaryFormat::COFF,
                                      {{Callee.Entry, &Callee}});
    EXPECT_EQ(Caller.Blocks[0].Ops[3].PrologueSave,
              Case < 4 || Case == 17 || Case == 18 || Case == 22);
    EXPECT_FALSE(Callee.Blocks[0].Ops[2].PrologueSave);
    EXPECT_EQ(Callee.Blocks[0].Ops.size(), Before.size());
    EXPECT_EQ(Callee.Blocks[0].Ops.back().Inputs[0], Condition);
  }
}

TEST(SourceFrameBorrows, PrivateLeafSpillsRetainEveryReloadedPointerUse) {
  for (unsigned Case = 0; Case != 29; ++Case) {
    SCOPED_TRACE(Case);
    MedFunc Caller;
    Caller.Entry = 0x1000;
    Caller.CC = CallingConv::Win64;
    Caller.FrameSize = 0x38;
    auto Word = temp(20);
    Word.Size = 4;
    MedBlock Entry;
    Entry.Id = 0;
    Entry.StartAddr = Caller.Entry;
    Entry.Ops = {
        op(NdOp::COPY, sp(0), {sp(0)}),
        op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(0x38, 8)}),
        op(NdOp::INT_ADD, temp(10), {sp(1), MedVar::makeConst(0x20, 8)}),
        op(NdOp::INT_ADD, temp(11), {sp(1), MedVar::makeConst(0x24, 8)}),
        op(NdOp::STORE, none(),
           {temp(10), MedVar::makeUnspecified(4, Arch::X64)}),
        op(NdOp::STORE, none(), {temp(11), MedVar::makeConst(37, 4)}),
        op(NdOp::CALL, Word, {MedVar::makeConst(0x2000, 8), temp(11)}),
        op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(0x38, 8)}),
        op(NdOp::RETURN, none(), {Word})};
    Entry.Ops[6].CalleeRegisterArgs = 1;
    Entry.Ops[6].CalleeStackArgs = 0;
    Entry.Ops[6].CalleeVectorArgs = 0;
    Caller.Blocks = {Entry};
    MedCallInfo Call;
    Call.BlockId = 0;
    Call.OpIdx = 6;
    Call.TargetAddr = 0x2000;
    Call.Args = {temp(11)};
    Caller.CallInfos = {Call};

    MedFunc Callee;
    Callee.Entry = Call.TargetAddr;
    Callee.CC = CallingConv::Win64;
    Callee.FrameSize = 8;
    Callee.Params = {rcx(0)};
    MedBlock Body;
    Body.Id = 0;
    Body.StartAddr = Callee.Entry;
    Body.Ops = {op(NdOp::COPY, sp(0), {sp(0)}),
                op(NdOp::COPY, rcx(0), {rcx(0)}),
                op(NdOp::INT_SUB, sp(1), {sp(0), MedVar::makeConst(8, 8)}),
                op(NdOp::STORE, none(), {sp(1), rcx(0)}),
                op(NdOp::LOAD, temp(30), {sp(1)}),
                op(NdOp::LOAD, Word, {temp(30)}),
                op(NdOp::INT_ADD, sp(2), {sp(1), MedVar::makeConst(8, 8)}),
                op(NdOp::RETURN, none(), {Word})};
    if (Case == 1) {
      Body.Ops.insert(
          Body.Ops.begin() + 5,
          op(NdOp::INT_SUB, temp(31), {temp(30), MedVar::makeConst(4, 8)}));
      Body.Ops[6].Inputs[0] = temp(31);
    }
    if (Case == 2)
      Body.Ops.back().Inputs[0] = temp(30);
    if (Case == 3)
      Body.Ops.insert(
          Body.Ops.begin() + 5,
          op(NdOp::STORE, none(), {MedVar::makeConst(0x3000, 8), temp(30)}));
    if (Case == 4)
      Body.Ops[4].Output.Size = 4;
    if (Case == 5)
      Body.Ops.insert(
          Body.Ops.begin() + 4,
          op(NdOp::STORE, none(), {sp(1), MedVar::makeConst(0, 4)}));
    if (Case == 6)
      Body.Ops.insert(
          Body.Ops.begin() + 4,
          op(NdOp::STORE, none(), {MedVar::makeConst(0x3000, 8), sp(1)}));
    if (Case == 7)
      Body.Ops.back().Inputs[0] = sp(1);
    if (Case == 8 || Case == 9) {
      const auto Address = Case == 8 ? sp(0) : temp(31);
      if (Case == 9)
        Body.Ops.insert(
            Body.Ops.begin() + 3,
            op(NdOp::INT_ADD, temp(31), {sp(0), MedVar::makeConst(8, 8)}));
      for (auto &Op : Body.Ops)
        if (Op.Opcode == NdOp::STORE ||
            (Op.Opcode == NdOp::LOAD && Op.Output == temp(30)))
          Op.Inputs[0] = Address;
    }
    if (Case == 10)
      Callee.FrameSize = 4;
    if (Case == 11)
      Body.Ops[3].MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
    if (Case == 12)
      Body.Ops[4].MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
    if (Case == 13) {
      Body.Ops.insert(Body.Ops.begin() + 4, op(NdOp::COPY, sp(3), {sp(0)}));
      Body.Ops.insert(Body.Ops.begin() + 5, op(NdOp::COPY, sp(4), {sp(1)}));
    }
    if (Case == 14)
      std::swap(Body.Ops[3], Body.Ops[4]);
    if (Case == 15)
      Body.Ops[6].Inputs[1] = MedVar::makeConst(4, 8);
    if (Case == 16) {
      Body.Ops[5] =
          op(NdOp::STORE, none(), {temp(30), MedVar::makeConst(37, 4)});
      Body.Ops.back().Inputs[0] = MedVar::makeConst(37, 4);
    }
    if (Case == 17) {
      Body.Ops.insert(Body.Ops.begin() + 5, op(NdOp::LOAD, temp(31), {sp(1)}));
      Body.Ops[6].Inputs[0] = temp(31);
    }
    if (Case == 18)
      Body.Ops[3].PrologueSave = true;
    if (Case == 19)
      Body.Ops.insert(Body.Ops.begin() + 4,
                      op(NdOp::INTRINSIC, none(),
                         {MedVar::makeConst(unsigned(Intrinsic::Pause), 4)}));
    if (Case >= 20 && Case <= 23) {
      // A full replacement cuts the earlier transport edge. A partial one
      // combines pointer bytes and must not acquire the replacement's offset.
      Body.Ops.insert(
          Body.Ops.begin() + 3,
          op(NdOp::INT_SUB, temp(32), {rcx(0), MedVar::makeConst(4, 8)}));
      Body.Ops[4].Inputs[1] = temp(32);
      auto Replacement = rcx(0);
      if (Case == 21)
        Replacement.Size = 4;
      Body.Ops.insert(Body.Ops.begin() + 5,
                      op(NdOp::STORE, none(), {sp(1), Replacement}));
      if (Case == 22)
        Body.Ops[5].Dead = true;
      if (Case == 23)
        Body.Ops[5].PrologueSave = true;
    }
    if (Case == 24 || Case == 26) {
      // A second argument can address the future callee slot. Its indirect
      // reload must not hide the borrowed pointer's adjacent-byte read.
      Caller.Blocks[0].Ops.insert(
          Caller.Blocks[0].Ops.begin() + 6,
          op(NdOp::INT_SUB, temp(12), {sp(1), MedVar::makeConst(16, 8)}));
      auto &Invoke = Caller.Blocks[0].Ops[7];
      Invoke.addInput(temp(12));
      Invoke.CalleeRegisterArgs = 2;
      Caller.CallInfos[0].OpIdx = 7;
      Caller.CallInfos[0].Args.push_back(temp(12));
      const auto Other =
          reg(4, getTargetRegInfo(Arch::X64).Win64ParamRegs[1], 0);
      Callee.Params.push_back(Other);
      if (Case == 24) {
        Body.Ops[4].Inputs[0] = Other;
        Body.Ops.insert(
            Body.Ops.begin() + 5,
            op(NdOp::INT_SUB, temp(31), {temp(30), MedVar::makeConst(4, 8)}));
        Body.Ops[6].Inputs[0] = temp(31);
      } else {
        // With caller entry SP 0x10000, this partial alias write changes
        // the saved pointer from the known neighbor to the unknown word.
        Body.Ops.insert(
            Body.Ops.begin() + 4,
            op(NdOp::STORE, none(), {Other, MedVar::makeConst(0xFFE8, 4)}));
      }
    }
    if (Case == 25 || Case >= 27) {
      // Even the borrow itself may name the future slot. Loading through it
      // then returns that pointer, allowing the caller to observe its frame.
      Caller.Blocks[0].Ops[3] =
          op(NdOp::INT_SUB, temp(11), {sp(1), MedVar::makeConst(16, 8)});
      Caller.Blocks[0].Ops[6].Output = temp(40);
      Caller.Blocks[0].Ops.insert(
          Caller.Blocks[0].Ops.begin() + 7,
          op(NdOp::INT_ADD, temp(41), {temp(40), MedVar::makeConst(0x30, 8)}));
      Caller.Blocks[0].Ops.insert(Caller.Blocks[0].Ops.begin() + 8,
                                  op(NdOp::LOAD, Word, {temp(41)}));
      Body.Ops[5].Output = temp(32);
      Body.Ops.back().Inputs[0] = temp(32);
    }
    if (Case >= 27) {
      // Query the same callee with and without located-spill permission.
      // Reverse the SSA-use traversal order without changing either call.
      auto Address =
          op(NdOp::INT_ADD, temp(12), {sp(1), MedVar::makeConst(0x24, 8)});
      if (Case == 28)
        std::swap(Address, Caller.Blocks[0].Ops[3]);
      auto Invoke = Caller.Blocks[0].Ops[6];
      Invoke.Output = temp(42);
      Invoke.Inputs[1] = temp(12);
      Caller.Blocks[0].Ops.insert(Caller.Blocks[0].Ops.begin() + 6, Address);
      Caller.Blocks[0].Ops.insert(Caller.Blocks[0].Ops.begin() + 7, Invoke);
      Caller.CallInfos[0].OpIdx = 8;
      auto Located = Caller.CallInfos[0];
      Located.OpIdx = 7;
      Located.Args = {temp(12)};
      Caller.CallInfos.insert(Caller.CallInfos.begin(), Located);
    }
    Callee.Blocks = {Body};
    const auto Before = Callee.Blocks[0].Ops;
    markUnobservedBorrowedFrameStores(Caller, Arch::X64, BinaryFormat::COFF,
                                      {{Callee.Entry, &Callee}});
    EXPECT_EQ(Caller.Blocks[0].Ops[4].PrologueSave,
              Case == 0 || Case == 16 || Case == 17 || Case == 18 ||
                  Case == 20);
    EXPECT_FALSE(Caller.Blocks[0].Ops[5].PrologueSave);
    EXPECT_EQ(Callee.Blocks[0].Ops.size(), Before.size());
    EXPECT_EQ(Callee.Blocks[0].Ops[3].PrologueSave, Before[3].PrologueSave);
  }
}

/// `push reg` of a register that carries nothing into the function, and what
/// follows it. The slot is the word below the entry stack pointer.
class ScratchPush {
public:
  explicit ScratchPush(uint64_t Register = x86reg::RAX,
                       BinaryFormat Format = BinaryFormat::COFF)
      : Pushed(reg(kScratch, Register, 0)), Format(Format) {
    Func.Entry = 0x1000;
    Func.CC = Format == BinaryFormat::COFF ? CallingConv::Win64
                                           : CallingConv::SysV_AMD64;
    Func.FrameSize = 8;
    block();
    add(op(NdOp::COPY, sp(0), {sp(0)}));
    add(op(NdOp::COPY, Pushed, {Pushed}));
    add(op(NdOp::INT_SUB, Slot, {sp(0), number(8)}));
    add(op(NdOp::STORE, none(), {Slot, Pushed}));
  }

  static MedVar number(uint64_t Value) { return MedVar::makeConst(Value, 8); }

  /// Goes on in a new block, which no other block leads to yet.
  int block() {
    MedBlock Block;
    Block.Id = int(Func.Blocks.size());
    Block.StartAddr = Func.Entry + 0x10 * Block.Id;
    Func.Blocks.push_back(std::move(Block));
    return Func.Blocks.back().Id;
  }
  void go(int From, int To) {
    Func.Blocks[From].Succs.push_back(To);
    Func.Blocks[To].Preds.push_back(From);
  }
  void raise(int From, int To,
             ExceptionalEdgeKind Kind = ExceptionalEdgeKind::SEHHandler) {
    ExceptionalEdge Edge;
    Edge.BlockId = To;
    Edge.Kind = Kind;
    Func.Blocks[From].ExceptionalSuccs.push_back(Edge);
    Edge.BlockId = From;
    Func.Blocks[To].ExceptionalPreds.push_back(Edge);
  }

  void add(MedOp Op) { Func.Blocks.back().Ops.push_back(std::move(Op)); }
  /// A load of \p Size bytes at \p Offset of the slot.
  MedVar load(uint16_t Size = 8, uint64_t Offset = 0) {
    MedVar Value = temp(Next++);
    Value.Size = Size;
    add(op(NdOp::LOAD, Value, {at(Offset)}));
    return Value;
  }
  void store(uint16_t Size = 8, uint64_t Offset = 0) {
    add(op(NdOp::STORE, none(), {at(Offset), MedVar::makeConst(1, Size)}));
  }
  void call(std::initializer_list<MedVar> Args) {
    MedCallInfo Call;
    Call.BlockId = Func.Blocks.back().Id;
    Call.OpIdx = int(Func.Blocks.back().Ops.size());
    Call.TargetAddr = 0x3000;
    Call.Args = Args;
    add(op(NdOp::CALL, none(), {number(0x3000)}));
    Func.CallInfos.push_back(Call);
  }
  void ret(MedVar Value = MedVar::makeConst(0, 8)) {
    add(op(NdOp::RETURN, none(), {Value}));
  }

  /// Stores what \p Register held at the entry, \p Below the slot.
  void save(uint64_t Register, uint64_t Below, uint16_t Size = 8) {
    MedVar Value = reg(Next++, Register, 0);
    Value.Size = Size;
    // The seeds of the registers read come first.
    auto &Entry = Func.Blocks[0].Ops;
    Entry.insert(Entry.begin() + 1, op(NdOp::COPY, Value, {Value}));
    ++Push;
    const MedVar Address = temp(Next++);
    add(op(NdOp::INT_SUB, Address, {Slot, number(Below)}));
    add(op(NdOp::STORE, none(), {Address, Value}));
    Func.FrameSize = std::max<uint64_t>(Func.FrameSize, 8 + Below);
  }

  bool leftOut() {
    markUndefinedScratchStores(Func, Arch::X64, Format);
    return Func.Blocks[0].Ops[Push].PrologueSave;
  }
  /// The registers it keeps for the code it interrupted, in store order.
  std::vector<uint64_t> interrupted() const {
    std::vector<uint64_t> Registers;
    for (const MedVar &V : interruptedRegisters(Func, Arch::X64, Format))
      Registers.push_back(V.RegOff);
    return Registers;
  }

  MedFunc Func;
  const MedVar Slot = sp(1);

private:
  MedVar at(uint64_t Offset) {
    if (!Offset)
      return Slot;
    const MedVar Address = temp(Next++);
    add(op(NdOp::INT_ADD, Address, {Slot, number(Offset)}));
    return Address;
  }

  enum : int { kScratch = 9 };
  const MedVar Pushed;
  const BinaryFormat Format;
  int Next = 40;
  size_t Push = 3;
};

TEST(UndefinedScratchStores, OnlyARegisterThatCarriesNothingLeavesNoValue) {
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF})
    for (uint64_t Register : {x86reg::RAX, x86reg::R10, x86reg::R11}) {
      SCOPED_TRACE(Register);
      ScratchPush P(Register, Format);
      P.ret();
      EXPECT_TRUE(P.leftOut());
    }
  // RCX is an argument, and RBX the caller's.
  for (uint64_t Register : {x86reg::RCX, x86reg::RBX}) {
    ScratchPush P(Register);
    P.ret();
    EXPECT_FALSE(P.leftOut());
  }
  ScratchPush Variadic;
  Variadic.Func.IsVariadic = true;
  Variadic.ret();
  EXPECT_FALSE(Variadic.leftOut());
}

TEST(UndefinedScratchStores, AByteReadBackKeepsTheStore) {
  ScratchPush Read;
  Read.ret(Read.load());
  EXPECT_FALSE(Read.leftOut());
  // `pop rcx` frees the slot, and nothing looks at the register after it.
  ScratchPush Popped;
  Popped.load();
  Popped.ret();
  EXPECT_TRUE(Popped.leftOut());
  ScratchPush Reused;
  Reused.store();
  Reused.ret(Reused.load());
  EXPECT_TRUE(Reused.leftOut());
  ScratchPush Half;
  Half.store(4);
  Half.ret(Half.load());
  EXPECT_FALSE(Half.leftOut());
  ScratchPush Halves;
  Halves.store(4);
  Halves.store(4, 4);
  Halves.ret(Halves.load());
  EXPECT_TRUE(Halves.leftOut());
}

TEST(UndefinedScratchStores, EveryWayToTheReadCounts) {
  // One arm fills the slot, the other leads to the read as it is.
  for (bool Both : {false, true}) {
    ScratchPush P;
    P.add(op(NdOp::COND_BR, none(), {ScratchPush::number(0x1020), rcx(0)}));
    const int First = P.block();
    P.store();
    const int Second = P.block();
    if (Both)
      P.store();
    const int Join = P.block();
    P.ret(P.load());
    P.go(0, First);
    P.go(0, Second);
    P.go(First, Join);
    P.go(Second, Join);
    EXPECT_EQ(P.leftOut(), Both);
  }
}

TEST(UndefinedScratchStores, AnExceptionReachesTheSlotFromAnyOperation) {
  // The body fills the slot, but an operation before that may raise.
  for (bool HandlerFills : {false, true}) {
    ScratchPush P;
    const int Body = P.block();
    P.store();
    P.ret();
    const int Handler = P.block();
    if (HandlerFills)
      P.store();
    P.ret(P.load());
    P.go(0, Body);
    P.raise(Body, Handler);
    EXPECT_EQ(P.leftOut(), HandlerFills);
  }
}

TEST(UndefinedScratchStores, AnItaniumPadSeesTheSlotAtTheFirstPossibleFault) {
  // Exception personalities do not determine whether faults can propagate.
  // When no operation explains the edge, preserve the incoming value.
  enum class Body {
    FillsThenCalls,
    CallsThenFills,
    OnlyFills,
    DividesThenFills,
    LoadsThenFills,
    FillsThenDivides
  };
  for (const auto Personality : {ExceptionPersonality::GxxPersonalityV0,
                                 ExceptionPersonality::GnatPersonalityV0})
    for (Body Order : {Body::FillsThenCalls, Body::CallsThenFills,
                       Body::OnlyFills, Body::DividesThenFills,
                       Body::LoadsThenFills, Body::FillsThenDivides}) {
      SCOPED_TRACE(int(Personality));
      SCOPED_TRACE(int(Order));
      ScratchPush P(x86reg::RAX, BinaryFormat::ELF);
      auto &EH = P.Func.ExceptionMetadata.emplace();
      EH.Personality = Personality;
      EH.Itanium.emplace().IsCallSiteAddressForm = true;
      const int Block = P.block();
      const auto Divide = [&] {
        P.add(op(NdOp::INT_DIV, temp(25), {ScratchPush::number(77), rcx(0)}));
      };
      if (Order == Body::DividesThenFills)
        Divide();
      if (Order == Body::LoadsThenFills)
        P.add(op(NdOp::LOAD, temp(25), {rcx(0)}));
      if (Order != Body::CallsThenFills)
        P.store();
      if (Order == Body::FillsThenDivides)
        Divide();
      if (Order != Body::OnlyFills)
        P.call({});
      if (Order == Body::CallsThenFills)
        P.store();
      P.ret();
      const int Handler = P.block();
      P.ret(P.load());
      P.go(0, Block);
      P.raise(Block, Handler, ExceptionalEdgeKind::ItaniumCleanupPad);
      EXPECT_EQ(P.leftOut(), Order == Body::FillsThenCalls ||
                                 Order == Body::FillsThenDivides);
    }
}

TEST(UndefinedScratchStores, ARoutineFillsTheLocalItIsHanded) {
  // `int x; get(&x); return x;` with the local in the pushed slot. RAX held
  // nothing, but R10 may hold a nested function's frame.
  for (uint64_t Register : {x86reg::RAX, x86reg::R10}) {
    ScratchPush P(Register);
    P.call({rcx(0)});
    P.call({P.Slot});
    P.ret(P.load());
    EXPECT_EQ(P.leftOut(), Register == x86reg::RAX);
  }
  // Read before the routine has it, the slot holds what was pushed.
  ScratchPush Early;
  const MedVar Value = Early.load();
  Early.call({Early.Slot});
  Early.ret(Value);
  EXPECT_FALSE(Early.leftOut());
  ScratchPush Elsewhere;
  Elsewhere.call({rcx(0)});
  Elsewhere.ret(Elsewhere.load());
  EXPECT_FALSE(Elsewhere.leftOut());
}

TEST(UndefinedScratchStores, AnUnknownJumpMayReadTheSlot) {
  for (bool Known : {false, true}) {
    ScratchPush P;
    P.add(op(NdOp::INDIR_BR, none(), {rcx(0)}));
    const int Quiet = P.block();
    P.ret();
    const int Reads = P.block();
    P.store();
    P.ret(P.load());
    if (Known) {
      P.go(0, Quiet);
      P.go(0, Reads);
    }
    EXPECT_EQ(P.leftOut(), Known);
  }
}

/// A push of a value and what the function does while the word stands.
class StandingPush : public ScratchPush {
public:
  StandingPush() : ScratchPush(x86reg::RAX, BinaryFormat::ELF) {}

  /// `add rsp, 8`: the word lies below the stack pointer after it.
  void release() { add(op(NdOp::INT_ADD, sp(Released++), {Slot, number(8)})); }
  /// A call whose callee reads \p Positional arguments, -1 for an unknown
  /// callee: a seventh is the word the stack pointer is at.
  MedOp &calls(int Positional) {
    MedOp Call = op(NdOp::CALL, none(), {number(0x3000)});
    Call.CalleeRegisterArgs = Positional < 0 ? -1 : std::min(Positional, 6);
    Call.CalleeStackArgs = Positional;
    add(Call);
    return Func.Blocks.back().Ops.back();
  }
  void leaves(Intrinsic Id) {
    add(op(NdOp::INTRINSIC, none(),
           {MedVar::makeConst(static_cast<uint64_t>(Id), 4)}));
  }
  /// Whether nothing reads the word.
  bool unread() {
    markUnreadPushes(Func, Arch::X64, BinaryFormat::ELF);
    const MedOp &Store = Func.Blocks[0].Ops[3];
    EXPECT_EQ(Store.PrologueSave, Store.Inputs[1].isConst());
    return Store.PrologueSave;
  }

private:
  int Released = 2;
};

TEST(UnreadPushes, Win32ASelectorMayReturnEitherImageWord) {
  enum Shape {
    Choose,
    Reverse,
    NoArguments,
    NoRoom,
    ShortArgument,
    MissingArgument,
    OtherPosition,
    UnknownLayout,
    Uncounted,
    InRegister,
    OtherSlotWidth,
    LostAddress,
    UnknownIncrement,
    ShortObject,
    ExtraInput,
    PastInput,
    NoLeaf,
    MoreCalls,
    LeafReadsFrame,
    NumericArm,
    NumericResult,
    PartialResult,
    DifferentLoad,
    Escape,
    PartialWrite
  };
  const auto Narrow = [](MedVar V) {
    V.TheArch = Arch::X86;
    V.Size = 4;
    return V;
  };
  const auto Word = [](unsigned I) { return MedVar::makeConst(I, 4); };
  const auto AX = [&](int V) { return Narrow(reg(5, x86reg::RAX, V)); };
  const auto SP = Narrow(sp(0)), Slot = Narrow(sp(1)), ArgSP = Narrow(sp(2));
  for (Shape Mode :
       {Choose,           Reverse,         NoArguments,    NoRoom,
        ShortArgument,    MissingArgument, OtherPosition,  UnknownLayout,
        Uncounted,        InRegister,      OtherSlotWidth, LostAddress,
        UnknownIncrement, ShortObject,     ExtraInput,     PastInput,
        NoLeaf,           MoreCalls,       LeafReadsFrame, NumericArm,
        NumericResult,    PartialResult,   DifferentLoad,  Escape,
        PartialWrite}) {
    SCOPED_TRACE(Mode);
    BinaryImage Image;
    Image.Arch = Arch::X86;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits32;
    auto &Data = Image.Segments.emplace_back();
    Data.VA = 0x4000;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Size = Data.FileSz = 16;
    Data.Data.resize(Data.Size);
    const auto Object = [&](int Offset, bool Scalar = false) {
      return MedVar::makeConst(Data.VA + Offset, 4,
                               Scalar ? ConstantAddressProvenance::Scalar
                                      : ConstantAddressProvenance::DataAddress);
    };

    MedFunc Caller, ChooseWord, Supply;
    Caller.Entry = 0x1000;
    ChooseWord.Entry = 0x2000;
    Supply.Entry = 0x3000;
    Caller.FrameSize = 8;
    Caller.CC = Mode == NoArguments ? CallingConv::Unknown : CallingConv::CDECL;
    ChooseWord.CC = Supply.CC = CallingConv::CDECL;
    const auto Block = [](MedFunc &F) -> MedBlock & {
      auto &B = F.Blocks.emplace_back();
      B.Id = 0;
      B.StartAddr = F.Entry;
      return B;
    };
    auto &Leaf = Block(Supply);
    const auto FromLeaf =
        Object(Mode == ShortObject ? 14 : 4, Mode == NumericResult);
    if (Mode == LeafReadsFrame)
      Leaf.Ops.push_back(op(NdOp::LOAD, Narrow(temp(8)), {SP}));
    Leaf.Ops.push_back(op(NdOp::RETURN, none(), {FromLeaf}));

    // Choose between an address and the result of a call made on both paths.
    auto &Body = Block(ChooseWord);
    auto &P = ChooseWord.Params.emplace_back();
    P = Narrow(temp(0));
    P.Kind = MedVar::Param;
    P.RegOff = kNoParamReg;
    P.SSAVer = 0;
    Body.Ops.push_back(op(NdOp::COPY, SP, {SP}));
    auto &Inner = ChooseWord.CallInfos.emplace_back();
    Inner.BlockId = Body.Id;
    Inner.OpIdx = Body.Ops.size();
    Inner.TargetAddr = Supply.Entry;
    Body.Ops.push_back(op(NdOp::CALL, AX(1), {Word(Supply.Entry)}));
    if (Mode == MoreCalls)
      Body.Ops.push_back(op(NdOp::INDIR_CALL, none(), {P}));
    auto Condition = Narrow(temp(20));
    Condition.Size = 1;
    auto Input = P;
    if (Mode == PastInput)
      ++Input.Id;
    Body.Ops.push_back(op(NdOp::INT_EQUAL, Condition, {Input, Word(0)}));
    auto L = Object(0, Mode == NumericArm), R = AX(1);
    if (Mode == Reverse)
      std::swap(L, R);
    if (Mode == PartialResult)
      R.Size = 2;
    Body.Ops.push_back(op(NdOp::SELECT, AX(2), {Condition, L, R}));
    Body.Ops.push_back(op(NdOp::RETURN, none(), {AX(2)}));
    if (Mode == ExtraInput) {
      ++Input.Id;
      ChooseWord.Params.push_back(Input);
    }

    auto &B = Block(Caller);
    B.Ops = {op(NdOp::COPY, SP, {SP}), op(NdOp::COPY, AX(0), {AX(0)}),
             op(NdOp::INT_SUB, Slot, {SP, Word(4)}),
             op(NdOp::STORE, none(), {Slot, AX(0)})};
    if (Mode != NoRoom) {
      B.Ops.push_back(op(NdOp::INT_SUB, ArgSP, {Slot, Word(4)}));
      B.Ops.push_back(op(NdOp::STORE, none(), {ArgSP, Word(1)}));
    }
    auto &Call = Caller.CallInfos.emplace_back();
    Call.BlockId = B.Id;
    Call.OpIdx = B.Ops.size();
    Call.TargetAddr = ChooseWord.Entry;
    if (Mode != MissingArgument) {
      Call.Args.push_back(MedVar::makeConst(1, Mode == ShortArgument ? 2 : 4));
      Call.StackArgumentsCounted = Mode != Uncounted;
      Call.IntegerRegisterArgCount = Mode == InRegister ? 1 : 0;
      Call.FloatingRegisterArgCount = 0;
      if (Mode != UnknownLayout)
        Call.StackArgumentOffsets = {Mode == OtherPosition ? 4 : 0};
      Call.StackArgumentSlotBytes = Mode == OtherSlotWidth ? 2 : 4;
    }
    B.Ops.push_back(op(NdOp::CALL, AX(1), {Word(ChooseWord.Entry)}));
    if (Mode != NoRoom)
      B.Ops.push_back(op(NdOp::INT_ADD, Narrow(sp(3)), {ArgSP, Word(4)}));
    const auto Count = Narrow(temp(12)), Next = Narrow(temp(13));
    B.Ops.push_back(op(NdOp::LOAD, Count, {Object(4)}));
    B.Ops.push_back(
        op(NdOp::INT_ADD, Next,
           {Count,
            Mode == UnknownIncrement
                ? Word(7)
                : MedVar::makeConst(7, 4, ConstantAddressProvenance::Scalar)}));
    B.Ops.push_back(
        op(NdOp::STORE, none(), {Object(4), Mode == Escape ? Slot : Next}));
    auto Address = temp(14);
    Address.TheArch = Arch::X86;
    B.Ops.push_back(op(Mode == LostAddress ? NdOp::INT_SEXT : NdOp::INT_ZEXT,
                       Address,
                       {Mode == DifferentLoad ? Narrow(rcx(0)) : AX(1)}));
    auto Read = Narrow(temp(15));
    B.Ops.push_back(op(NdOp::LOAD, Read, {Address}));
    if (Mode == PartialWrite)
      Read.Size = 2;
    B.Ops.push_back(op(NdOp::STORE, none(), {Slot, Read}));
    B.Ops.push_back(op(NdOp::RETURN, none(), {Word(0)}));
    std::map<va_t, const MedFunc *> Bodies{{ChooseWord.Entry, &ChooseWord}};
    if (Mode != NoLeaf)
      Bodies.emplace(Supply.Entry, &Supply);
    markCalleeSavesNoCalleeReads(Caller, Image.Arch, Image.Format, Bodies,
                                 &Image);
    EXPECT_EQ(B.Ops[3].PrologueSave,
              Mode == Choose || Mode == Reverse || Mode == NoArguments);
    EXPECT_FALSE(B.Ops[Call.OpIdx].Dead);
  }
}

TEST(UnreadPushes, Win32AllocationCanCrossAProvenLeaf) {
  enum class Use {
    Replaced,
    WideImageAddress,
    Released,
    StackValue,
    Truncated,
    OutOfRange,
    Passed,
    OnlyPart,
    BeforeCall,
    MissingBody,
    Unresolved,
    ReadsStack,
    Promoted,
    ThroughRegister,
    Numeric,
    NestedCall,
    Escaped,
    Handler
  };
  const auto Narrow = [](MedVar V) {
    V.TheArch = Arch::X86;
    V.Size = 4;
    return V;
  };
  const auto Word = [](unsigned I) { return MedVar::makeConst(I, 4); };
  for (Use Case :
       {Use::Replaced, Use::WideImageAddress, Use::Released, Use::StackValue,
        Use::Truncated, Use::OutOfRange, Use::Passed, Use::OnlyPart,
        Use::BeforeCall, Use::MissingBody, Use::Unresolved, Use::ReadsStack,
        Use::Promoted, Use::ThroughRegister, Use::Numeric, Use::NestedCall,
        Use::Escaped, Use::Handler}) {
    SCOPED_TRACE(static_cast<int>(Case));
    BinaryImage Image;
    Image.Arch = Arch::X86;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits32;
    auto &Data = Image.Segments.emplace_back();
    Data.VA = Case == Use::OutOfRange ? UINT64_C(0x100004000) : 0x4000;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Size = Data.FileSz = 16;
    Data.Data.resize(Data.Size);
    const auto Width =
        Case == Use::Truncated                                     ? 2
        : Case == Use::WideImageAddress || Case == Use::OutOfRange ? 8
                                                                   : 4;
    const auto Global = MedVar::makeConst(
        Data.VA, Width,
        Case == Use::Numeric ? ConstantAddressProvenance::Scalar
                             : ConstantAddressProvenance::DataAddress);
    MedFunc F, Leaf;
    F.Entry = 0x1000;
    F.FrameSize = 4;
    Leaf.Entry = 0x2000;
    F.CC = Leaf.CC = CallingConv::CDECL;
    const auto SP = Narrow(sp(0)), Slot = Narrow(sp(1));
    const auto EAX = Narrow(reg(5, x86reg::RAX, 0));
    auto &B = F.Blocks.emplace_back();
    B.Id = 0;
    B.StartAddr = F.Entry;
    B.Ops = {op(NdOp::COPY, SP, {SP}), op(NdOp::COPY, EAX, {EAX}),
             op(NdOp::INT_SUB, Slot, {SP, Word(4)}),
             op(NdOp::STORE, none(), {Slot, EAX})};
    if (Case == Use::BeforeCall)
      B.Ops.push_back(op(NdOp::LOAD, Narrow(temp(21)), {Slot}));
    if (Case == Use::Released)
      B.Ops.push_back(op(NdOp::INT_ADD, Narrow(sp(3)), {Slot, Word(8)}));
    if (Case == Use::StackValue) {
      auto Saved = Narrow(temp(23));
      Saved.Kind = MedVar::Stack;
      Saved.StackOff = -4;
      B.Ops.push_back(op(NdOp::COPY, Narrow(temp(24)), {Saved}));
    }
    if (Case == Use::Escaped)
      B.Ops.push_back(op(NdOp::STORE, none(), {Global, Slot}));
    if (Case == Use::Handler)
      B.ExceptionalSuccs.emplace_back().BlockId = 1;
    auto &Call = F.CallInfos.emplace_back();
    Call.BlockId = B.Id;
    Call.OpIdx = B.Ops.size();
    Call.TargetAddr = Leaf.Entry;
    if (Case == Use::Passed)
      Call.Args.push_back(Slot);
    B.Ops.push_back(op(Case == Use::Unresolved ? NdOp::INDIR_CALL : NdOp::CALL,
                       none(), {Word(Leaf.Entry)}));
    const auto Result = Narrow(temp(12));
    B.Ops.push_back(
        op(NdOp::STORE, none(),
           {Slot, MedVar::makeConst(9, Case == Use::OnlyPart ? 2 : 4)}));
    B.Ops.push_back(op(NdOp::LOAD, Result, {Slot}));
    B.Ops.push_back(op(NdOp::INT_ADD, Narrow(sp(2)), {Slot, Word(4)}));
    B.Ops.push_back(op(NdOp::RETURN, none(), {Result}));

    auto &L = Leaf.Blocks.emplace_back();
    L.Id = 0;
    L.StartAddr = Leaf.Entry;
    L.Ops.push_back(op(NdOp::COPY, SP, {SP}));
    MedVar Address = Global;
    if (Case == Use::ReadsStack) {
      Address = Narrow(temp(13));
      L.Ops.push_back(op(NdOp::INT_ADD, Address, {SP, Word(4)}));
    }
    if (Case == Use::ThroughRegister)
      Address = Narrow(rcx(0));
    if (Case == Use::Promoted) {
      MedVar P = Narrow(temp(0));
      P.Kind = MedVar::Param;
      P.RegOff = kNoParamReg;
      Leaf.Params.push_back(P);
      L.Ops.push_back(op(NdOp::STORE, none(), {Address, P}));
    }
    if (Case == Use::NestedCall)
      L.Ops.push_back(op(NdOp::CALL, none(), {Word(0x3000)}));
    L.Ops.push_back(op(NdOp::LOAD, Result, {Address}));
    L.Ops.push_back(op(NdOp::RETURN, none(), {Result}));
    std::map<va_t, const MedFunc *> Bodies;
    if (Case != Use::MissingBody)
      Bodies.emplace(Leaf.Entry, &Leaf);
    markCalleeSavesNoCalleeReads(F, Image.Arch, Image.Format, Bodies, &Image);
    EXPECT_EQ(B.Ops[3].PrologueSave,
              Case == Use::Replaced || Case == Use::WideImageAddress);
    EXPECT_FALSE(B.Ops[Call.OpIdx + 1].PrologueSave);
    EXPECT_FALSE(B.Ops[Call.OpIdx].Dead);
  }
}

TEST(UnreadPushes, ACallReadsTheWordsItsCalleeTakes) {
  for (int Positional : {-1, 0, 6, 7}) {
    SCOPED_TRACE(Positional);
    StandingPush P;
    P.calls(Positional);
    P.release();
    P.ret();
    EXPECT_EQ(P.unread(), Positional == 0 || Positional == 6);
  }
  // A variadic callee may read any word.
  StandingPush Variadic;
  Variadic.calls(1).CalleeVariadicFrom = 1;
  Variadic.release();
  Variadic.ret();
  EXPECT_FALSE(Variadic.unread());
  // A call through a pointer variable has the counts of the routine the
  // variable starts at. Another stored there may read a word that one ignores.
  for (int Positional : {-1, 0, 6, 7}) {
    SCOPED_TRACE(Positional);
    StandingPush Indirect;
    MedOp &Call = Indirect.calls(Positional);
    Call.Opcode = NdOp::INDIR_CALL;
    Call.Inputs[0] = rcx(0);
    Indirect.release();
    Indirect.ret();
    EXPECT_FALSE(Indirect.unread());
  }
  // Its own loads stand for the words an exact call reads.
  for (bool Read : {false, true}) {
    StandingPush Exact;
    if (Read)
      Exact.ret(Exact.load());
    Exact.calls(-1).ExactArguments = true;
    Exact.release();
    Exact.ret();
    EXPECT_EQ(Exact.unread(), !Read);
  }
  // A call made after the word is gone writes its return address there.
  StandingPush After;
  After.release();
  After.calls(-1);
  After.ret();
  EXPECT_TRUE(After.unread());
  // And one made with another value in the word reads that value.
  StandingPush Filled;
  Filled.store();
  Filled.calls(-1);
  Filled.release();
  Filled.ret();
  EXPECT_TRUE(Filled.unread());
}

TEST(UnreadPushes, AnAddressOfTheWordWrittenElsewhereKeepsIt) {
  // `push rax; mov rcx, [out]; xchg [rcx], rsp`: whoever reads the pointer
  // there finds the word.
  for (NdOp Opcode :
       {NdOp::STORE, NdOp::ATOMIC_XCHG, NdOp::ATOMIC_ADD, NdOp::ATOMIC_CMPXCHG})
    for (bool Address : {false, true}) {
      SCOPED_TRACE(testing::Message() << ndOpName(Opcode) << ":" << Address);
      StandingPush P;
      const MedVar Value = Address ? P.Slot : rcx(1);
      MedOp Write = op(Opcode, none(), {rcx(0), Value});
      if (Opcode == NdOp::ATOMIC_CMPXCHG)
        Write = op(Opcode, none(), {rcx(0), rcx(1), Value});
      if (Opcode != NdOp::STORE) {
        Write.Output = reg(20, x86reg::RDX, 1);
        Write.MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      }
      P.add(Write);
      P.calls(0);
      P.release();
      P.ret();
      EXPECT_EQ(P.unread(), !Address);
    }
}

TEST(UnreadPushes, APopIntoAnArgumentRegisterMayPassTheWord) {
  // `push rax; call f; pop rdx; call g`: RDX, the third argument register,
  // holds the word when g is called.
  for (int Takes : {-1, 0, 2, 3})
    for (bool ThroughPointer : {false, true}) {
      SCOPED_TRACE(testing::Message() << Takes << ":" << ThroughPointer);
      StandingPush P;
      P.calls(0);
      P.add(op(NdOp::LOAD, reg(20, x86reg::RDX, 1), {P.Slot}));
      P.release();
      MedOp &Call = P.calls(0);
      Call.CalleeRegisterArgs = Takes;
      // The counts of a call through a pointer variable are those of the
      // routine the variable starts at, which another may replace.
      if (ThroughPointer) {
        Call.Opcode = NdOp::INDIR_CALL;
        Call.Inputs[0] = rcx(0);
      }
      P.ret();
      EXPECT_EQ(P.unread(), !ThroughPointer && (Takes == 0 || Takes == 2));
    }
}

TEST(UnreadPushes, AWayOutLeavesAStandingWordToItsTarget) {
  // `push rax; ret` and `push rax; jmp f` go on through the word.
  for (bool Released : {false, true}) {
    SCOPED_TRACE(Released);
    StandingPush Returns;
    if (Released)
      Returns.release();
    Returns.ret();
    EXPECT_EQ(Returns.unread(), Released);
    StandingPush Jumps;
    if (Released)
      Jumps.release();
    MedOp &Jump = Jumps.calls(0);
    Jump.IsTailCall = true;
    Jumps.ret();
    EXPECT_EQ(Jumps.unread(), Released);
  }
  // A jump finds its arguments above the return address: the word above the
  // one the stack pointer is at is the seventh.
  for (int Positional : {6, 7}) {
    SCOPED_TRACE(Positional);
    StandingPush Argument;
    Argument.add(
        op(NdOp::INT_SUB, sp(9), {Argument.Slot, ScratchPush::number(8)}));
    MedOp &Jump = Argument.calls(Positional);
    Jump.IsTailCall = true;
    Jump.DoesNotReturn = true;
    EXPECT_FALSE(Argument.unread());
  }
  // A far return keeps the stack; a trap ends the program.
  StandingPush Far;
  Far.leaves(Intrinsic::Retf);
  EXPECT_FALSE(Far.unread());
  StandingPush Trap;
  Trap.leaves(Intrinsic::Ud2);
  EXPECT_TRUE(Trap.unread());
  StandingPush NoReturn;
  NoReturn.calls(0).DoesNotReturn = true;
  EXPECT_TRUE(NoReturn.unread());
  // A jump the graph does not follow.
  StandingPush Unknown;
  Unknown.add(op(NdOp::INDIR_BR, none(), {rcx(0)}));
  EXPECT_FALSE(Unknown.unread());
}

TEST(UnreadPushes, EveryPathTheWordStandsOnCounts) {
  for (bool Raises : {false, true})
    for (int Positional : {-1, 0}) {
      SCOPED_TRACE(testing::Message() << Raises << ":" << Positional);
      StandingPush P;
      if (!Raises)
        P.add(op(NdOp::COND_BR, none(), {ScratchPush::number(0x1020), rcx(0)}));
      // This arm ends the word's life; the other calls with it standing.
      const int Quiet = P.block();
      P.calls(0);
      P.release();
      P.ret();
      const int Other = P.block();
      PhiNode Stack;
      Stack.Output = sp(8);
      Stack.Args = {{Raises ? Quiet : 0, P.Slot}};
      P.Func.Blocks.back().Phis.push_back(Stack);
      P.calls(Positional);
      P.add(op(NdOp::INT_ADD, sp(9), {sp(8), ScratchPush::number(8)}));
      P.ret();
      P.go(0, Quiet);
      if (Raises)
        P.raise(Quiet, Other);
      else
        P.go(0, Other);
      EXPECT_EQ(P.unread(), Positional == 0);
    }
}

TEST(UndefinedScratchStores, ADispatcherSetsTheRegistersOfOtherBlocks) {
  // The same push in the block an exception enters stores what the
  // dispatcher left in RAX.
  ScratchPush P;
  P.ret();
  const int Handler = P.block();
  P.add(op(NdOp::STORE, none(), {P.Slot, reg(9, x86reg::RAX, 0)}));
  P.ret();
  P.raise(0, Handler);
  EXPECT_TRUE(P.leftOut());
  EXPECT_FALSE(P.Func.Blocks[Handler].Ops[0].PrologueSave);
}

TEST(UndefinedScratchStores, ARoutineThatIsNotCalledKeepsWhatItInterrupted) {
  // The entry of an interrupt saves RAX, R10 and R11 as the code it
  // interrupted left them.
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF}) {
    SCOPED_TRACE(Format == BinaryFormat::COFF ? "Win64" : "System V");
    ScratchPush P(x86reg::RAX, Format);
    P.save(x86reg::R10, 8);
    // Not in the entry block: the entry may dispatch on the interrupt first.
    P.go(0, P.block());
    P.save(x86reg::R11, 16);
    P.ret();
    EXPECT_FALSE(P.leftOut());
    for (const MedBlock &Block : P.Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        EXPECT_FALSE(Op.PrologueSave);
    EXPECT_EQ(P.interrupted(),
              (std::vector<uint64_t>{x86reg::RAX, x86reg::R10, x86reg::R11}));
    // R10 alone is a nested function's static chain, and a function that was
    // called finds nothing in the others.
    for (uint64_t Only : {x86reg::R10, x86reg::R11}) {
      ScratchPush Called(x86reg::RAX, Format);
      Called.save(Only, 8);
      Called.ret();
      EXPECT_TRUE(Called.leftOut());
      EXPECT_TRUE(Called.interrupted().empty());
    }
  }
}

TEST(UndefinedScratchStores, WhatAnInterruptedRoutineKeepsIsReadWhole) {
  ScratchPush P;
  P.save(x86reg::R10, 8);
  P.save(x86reg::R11, 16);
  P.save(x86reg::XMM4, 32, 16);
  // An argument register has its parameter, and any function can read its
  // caller's frame pointer back. A part of a register is not read alone.
  P.save(x86reg::RCX, 40);
  P.Func.Params = {reg(1, x86reg::RCX, 0)};
  P.save(x86reg::RBP, 48);
  P.save(x86reg::RDX, 56, 4);
  P.save(x86reg::XMM5, 64, 8);
  P.ret();
  EXPECT_EQ(P.interrupted(),
            (std::vector<uint64_t>{x86reg::RAX, x86reg::R10, x86reg::R11,
                                   x86reg::XMM4}));
  // A register an earlier write defines holds that.
  ScratchPush Written;
  Written.save(x86reg::R10, 8);
  Written.add(op(NdOp::COPY, reg(77, x86reg::R11, 0), {Written.number(1)}));
  Written.add(op(NdOp::STORE, none(), {Written.Slot, reg(77, x86reg::R11, 0)}));
  Written.ret();
  EXPECT_TRUE(Written.interrupted().empty());
}

/// `push rbx` as pushedRbx has it, with \p Call between save and restore. The
/// call receives the address of the saved word.
MedFunc handsOutTheSave(MedOp Call, va_t Target) {
  MedFunc Func = pushedRbx(CallingConv::Win64);
  Func.FrameSize = 40;
  auto &Ops = Func.Blocks.front().Ops;
  Ops[8].Output = sp(4);
  Ops[8].Inputs[0] = sp(3);
  Ops[6].Inputs[0] = sp(3);
  Ops.insert(Ops.begin() + 5,
             {op(NdOp::INT_SUB, sp(2), {sp(1), MedVar::makeConst(32, 8)}), Call,
              op(NdOp::INT_ADD, sp(3), {sp(2), MedVar::makeConst(32, 8)})});
  if (Call.Opcode == NdOp::CALL) {
    MedCallInfo Info;
    Info.BlockId = 0;
    Info.OpIdx = 6;
    Info.TargetAddr = Target;
    Info.Args = {sp(1)};
    Func.CallInfos.push_back(Info);
  }
  return Func;
}

TEST_P(MedPrologueSaves, OwnHandlersTakeTheFrameAndNotTheSave) {
  constexpr va_t Handler = 0x3000;
  for (va_t Target : {Handler, Handler + 0x100}) {
    SCOPED_TRACE(Target);
    MedFunc Func = handsOutTheSave(
        op(NdOp::CALL, none(), {MedVar::makeConst(Target, 8)}), Target);
    SEHScopeRecord Scope;
    Scope.Kind = SEHScopeKind::Finally;
    Scope.FilterOrFinallyVA = Handler;
    Func.ExceptionMetadata.emplace().SEH.emplace().Scopes = {Scope};
    markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(save(Func).PrologueSave, Target == Handler);
  }
}

/// A Win64 function at \p Entry whose body \p Ops follows the seed of its
/// first argument register and precedes its return.
MedFunc takesFirstArgument(va_t Entry, std::vector<MedOp> Ops) {
  MedFunc Func;
  Func.Entry = Entry;
  Func.CC = CallingConv::Win64;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Entry;
  Block.Ops = {op(NdOp::COPY, rcx(0), {rcx(0)})};
  Block.Ops.insert(Block.Ops.end(), Ops.begin(), Ops.end());
  Block.Ops.push_back(op(NdOp::RETURN, none(), {MedVar::makeConst(0, 8)}));
  Func.Blocks.push_back(std::move(Block));
  return Func;
}

TEST_P(MedPrologueSaves, ACalleeThatReachesOtherBytesLeavesTheSaveASave) {
  constexpr va_t Target = 0x3000;
  const auto Constant = [](int64_t Value) {
    return MedVar::makeConst(uint64_t(Value), 8);
  };
  // `[rcx + Distance]`, as the address of a load or a store.
  const auto At = [&](int64_t Distance) {
    return op(NdOp::INT_ADD, temp(20), {rcx(0), Constant(Distance)});
  };
  const MedOp Read = op(NdOp::LOAD, temp(21), {temp(20)});
  MedVar Word = temp(22);
  Word.Size = 4;
  // The low half of the register is a value of its own.
  MedVar Low = reg(5, rcx(0).RegOff, 0);
  Low.Size = 4;
  MedVar Second = reg(4, getTargetRegInfo(Arch::X64).Win64ParamRegs[1], 0);
  const MedOp Other = op(NdOp::CALL, none(), {Constant(0x4000)});
  // One whose callee is summarized lists the registers that callee reads.
  MedOp ReadsNone = Other, ReadsOne = Other;
  ReadsNone.CalleeRegisterArgs = 0;
  ReadsOne.addInput(rcx(0));
  ReadsOne.CalleeRegisterArgs = 1;
  const MedOp Keep = op(NdOp::COPY, rbx(1), {rcx(0)});
  const MedOp Clear = op(NdOp::COPY, rcx(1), {Constant(0)});
  MedOp Stops = Other;
  Stops.DoesNotReturn = true;
  struct Case {
    const char *Name;
    std::vector<MedOp> Body;
    bool LeftOut;
  };
  const Case Cases[] = {
      // Clang's outlined `__finally` body: the locals below the frame pointer.
      {"reads below", {At(-8), Read}, true},
      {"writes below",
       {At(-4), op(NdOp::STORE, none(), {temp(20), MedVar::makeConst(1, 4)})},
       true},
      {"reads above", {At(8), Read}, true},
      {"reads nothing", {}, true},
      {"reads the save", {op(NdOp::LOAD, temp(21), {rcx(0)})}, false},
      {"reads into the save", {At(-4), Read}, false},
      {"reads above, then the save",
       {At(8), Read, op(NdOp::LOAD, temp(25), {rcx(0)})},
       false},
      {"reads below, then the save",
       {At(-8), Read, op(NdOp::LOAD, temp(25), {rcx(0)})},
       false},
      {"subtracts a constant",
       {op(NdOp::INT_SUB, temp(20), {rcx(0), Constant(4)}),
        op(NdOp::LOAD, Word, {temp(20)})},
       true},
      {"reads its last byte", {At(7), Read}, false},
      {"writes the save",
       {op(NdOp::STORE, none(), {rcx(0), MedVar::makeConst(1, 4)})},
       false},
      {"adds an index",
       {op(NdOp::INT_ADD, temp(23), {rcx(0), Second}),
        op(NdOp::INT_ADD, temp(20), {temp(23), Constant(-8)}), Read},
       false},
      // A register calls preserve is not theirs to read, and the body gives
      // it back before it returns.
      {"keeps it in a register", {Keep, At(-8), Read}, true},
      {"keeps it in a register over a call", {Keep, Clear, Other}, true},
      {"keeps it in a scratch register over a call",
       {op(NdOp::COPY, reg(6, x86reg::R10, 1), {rcx(0)}), Clear, Other},
       false},
      {"reads the save through its copy",
       {Keep, op(NdOp::LOAD, temp(21), {rbx(1)})},
       false},
      {"runs an intrinsic while a register holds it",
       {Keep, Clear, op(NdOp::INTRINSIC, none(), {Constant(1)})},
       false},
      {"stores it",
       {At(-8), op(NdOp::STORE, none(), {temp(20), rcx(0)})},
       false},
      {"takes half of it", {op(NdOp::COPY, Word, {Low})}, true},
      {"computes with half of it",
       {op(NdOp::INT_AND, Word, {Low, MedVar::makeConst(7, 4)})},
       false},
      {"compares it",
       {op(NdOp::INT_LESS, Word, {Second, rcx(0)}),
        op(NdOp::INT_SUB, temp(23), {rcx(0), Second}),
        op(NdOp::INT_EQUAL, Word, {temp(23), Constant(0)})},
       true},
      // `mov al, [rcx + rdx]` after `sub rdx, rcx`, as a copy has it.
      {"reads at its distance",
       {op(NdOp::INT_SUB, temp(23), {rcx(0), Second}),
        op(NdOp::INT_ADD, temp(20), {Second, temp(23)}), Read},
       false},
      {"counts from no address",
       {op(NdOp::INT_SUB, temp(23), {rcx(0), Second}),
        op(NdOp::INT_RIGHT, temp(24), {temp(23), Constant(3)})},
       false},
      {"hands it on",
       {op(NdOp::CALL, none(), {Constant(0x4000), rcx(0)})},
       false},
      {"calls while the register holds it", {At(-8), Read, Other}, false},
      {"calls what reads no register", {ReadsNone}, true},
      {"calls what reads the register", {ReadsOne}, false},
      {"stops while the register holds it", {Clear, Stops}, true},
      {"calls after the register is written",
       {At(-8), Read, Clear, Other},
       true},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(C.Name);
    MedFunc Func = handsOutTheSave(
        op(NdOp::CALL, none(), {MedVar::makeConst(Target, 8)}), Target);
    markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    ASSERT_FALSE(save(Func).PrologueSave);
    const MedFunc Callee = takesFirstArgument(Target, C.Body);
    markCalleeSavesNoCalleeReads(Func, Arch::X64, BinaryFormat::COFF,
                                 {{Target, &Callee}});
    EXPECT_EQ(save(Func).PrologueSave, C.LeftOut);
  }
  // A body that returns the address, one of another function, and none.
  MedFunc Returns = takesFirstArgument(Target, {});
  Returns.Blocks[0].Ops.back().Inputs[0] = rcx(0);
  const MedFunc Elsewhere = takesFirstArgument(Target + 0x100, {});
  const std::map<va_t, const MedFunc *> Bodies[] = {
      {{Target, &Returns}}, {{Target, &Elsewhere}}, {}};
  for (const auto &Callees : Bodies) {
    MedFunc Func = handsOutTheSave(
        op(NdOp::CALL, none(), {MedVar::makeConst(Target, 8)}), Target);
    markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    markCalleeSavesNoCalleeReads(Func, Arch::X64, BinaryFormat::COFF, Callees);
    EXPECT_FALSE(save(Func).PrologueSave);
  }
  // Each operand is judged by its own register: the same address in a second
  // one observes the save where the body stores that register, and nothing
  // where the body never reads it.
  const auto Caller = [&] {
    MedFunc Func = handsOutTheSave(
        op(NdOp::CALL, none(), {MedVar::makeConst(Target, 8)}), Target);
    return Func;
  };
  const std::vector<MedOp> Below{At(-8), Read};
  const auto LeftOut = [&](MedFunc Func, const MedFunc &Callee) {
    markCalleeSavesNoCalleeReads(Func, Arch::X64, BinaryFormat::COFF,
                                 {{Target, &Callee}});
    return save(Func).PrologueSave;
  };
  for (bool Stored : {false, true}) {
    SCOPED_TRACE(Stored);
    std::vector<MedOp> Body = Below;
    if (Stored)
      Body.push_back(op(NdOp::STORE, none(), {temp(20), Second}));
    const MedFunc Callee = takesFirstArgument(Target, Body);
    MedFunc Twice = Caller();
    Twice.CallInfos.front().Args.push_back(sp(1));
    markStackAccesses(Twice, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(LeftOut(Twice, Callee), !Stored);
    // An operand the operation itself lists has the position of its place.
    MedFunc Listed = Caller();
    MedOp &Call = Listed.Blocks[0].Ops[Listed.CallInfos.front().OpIdx];
    Call.addInput(sp(1));
    Call.CalleeRegisterArgs = 1;
    markStackAccesses(Listed, Arch::X64, BinaryFormat::COFF);
    EXPECT_TRUE(LeftOut(Listed, Callee));
  }
  const MedFunc Reader = takesFirstArgument(Target, Below);
  {
    // Another convention gives the position another register.
    MedFunc Foreign = Reader;
    Foreign.CC = CallingConv::SysV_AMD64;
    MedFunc Func = Caller();
    markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    EXPECT_FALSE(LeftOut(Func, Foreign));
    // A handler may run the body's code with another frame's registers.
    MedFunc Handled = Reader;
    Handled.Blocks[0].ExceptionalSuccs.emplace_back();
    EXPECT_FALSE(LeftOut(Func, Handled));
    // A body that leaves by a jump takes the register along.
    MedFunc Leaves = Reader;
    Leaves.Blocks[0].Ops.back() = op(NdOp::BRANCH, none(), {Constant(0x5000)});
    EXPECT_FALSE(LeftOut(Func, Leaves));
    // A value the address joins may be it, though nothing need read that.
    for (const auto &[Through, Expected] :
         {std::pair{MedOp(), true},
          std::pair{op(NdOp::INT_LESS, Word, {temp(24), Second}), true},
          std::pair{op(NdOp::LOAD, temp(25), {temp(24)}), false}}) {
      SCOPED_TRACE(int(Through.Opcode));
      std::vector<MedOp> Body = Below;
      if (Through.NumInputs)
        Body.push_back(Through);
      MedFunc Joined = takesFirstArgument(Target, Body);
      PhiNode Phi;
      Phi.Output = temp(24);
      Phi.Args = {{0, rcx(0)}};
      Joined.Blocks[0].Phis.push_back(Phi);
      EXPECT_EQ(LeftOut(Func, Joined), Expected);
    }
    // An argument its call record names, though the operation lists none.
    MedFunc Hands = takesFirstArgument(
        Target, {At(-8), Read, op(NdOp::COPY, rcx(1), {Constant(0)}), Other});
    EXPECT_TRUE(LeftOut(Func, Hands));
    MedCallInfo Record;
    Record.BlockId = 0;
    Record.OpIdx = 4;
    Record.TargetAddr = 0x4000;
    Record.Args = {temp(20)};
    Hands.CallInfos.push_back(Record);
    EXPECT_FALSE(LeftOut(Func, Hands));
  }
  {
    // The end of a table whose first entry is the other argument: `end - it`
    // over an entry's size counts entries, which the body reaches from there.
    // The difference itself leads from one address to the other.
    const auto Counts = [&](NdOp Divide, uint64_t By) {
      return takesFirstArgument(
          Target, {op(NdOp::COPY, temp(26), {Second}),
                   op(NdOp::INT_SUB, temp(23), {rcx(0), temp(26)}),
                   op(NdOp::INT_ADD, temp(27), {temp(23), Constant(7)}),
                   op(Divide, temp(28), {temp(27), Constant(int64_t(By))}),
                   op(NdOp::STORE, none(), {Second, temp(28)})});
    };
    for (bool Address : {true, false}) {
      SCOPED_TRACE(Address);
      MedFunc Func = Caller();
      Func.CallInfos.front().Args.push_back(Address ? sp(2) : Constant(64));
      markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
      EXPECT_EQ(LeftOut(Func, Counts(NdOp::INT_RIGHT, 3)), Address);
      EXPECT_EQ(LeftOut(Func, Counts(NdOp::INT_DIV, 24)), Address);
      EXPECT_FALSE(LeftOut(Func, Counts(NdOp::INT_RIGHT, 0)));
      EXPECT_FALSE(LeftOut(Func, Counts(NdOp::INT_DIV, 1)));
      EXPECT_FALSE(LeftOut(Func, Counts(NdOp::INT_MULT, 8)));
    }
  }
  {
    // An address four bytes into the save, which the body never uses.
    MedFunc Func = Caller();
    auto &Ops = Func.Blocks[0].Ops;
    Ops.insert(Ops.begin() + 5,
               op(NdOp::INT_ADD, temp(30), {sp(1), Constant(4)}));
    ++Func.CallInfos.front().OpIdx;
    Func.CallInfos.front().Args = {temp(30)};
    markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    ASSERT_FALSE(save(Func).PrologueSave);
    EXPECT_TRUE(LeftOut(Func, takesFirstArgument(Target, {})));
    // With a run-time index the callee starts from no address this proof
    // places.
    MedFunc Indexed = Caller();
    auto &Indexing = Indexed.Blocks[0].Ops;
    Indexing.insert(Indexing.begin() + 5,
                    op(NdOp::INT_ADD, temp(30), {sp(1), Second}));
    ++Indexed.CallInfos.front().OpIdx;
    Indexed.CallInfos.front().Args = {temp(30)};
    markStackAccesses(Indexed, Arch::X64, BinaryFormat::COFF);
    EXPECT_FALSE(LeftOut(Indexed, Reader));
  }
  {
    // The bodies settle the saves their operands point into and no other: a
    // save this body's own proof kept stays, whatever became of its reason.
    MedFunc Func = Caller();
    markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    Func.CallInfos.front().Args.clear();
    EXPECT_FALSE(LeftOut(Func, Reader));
  }
}

TEST_P(MedPrologueSaves, AnAlignmentCheckReadsNothingOfTheSave) {
  for (Intrinsic Check : {Intrinsic::RequireAligned, Intrinsic::Fxrstor}) {
    SCOPED_TRACE(int(Check));
    MedFunc Func = handsOutTheSave(op(NdOp::INTRINSIC, none(),
                                      {MedVar::makeConst(uint64_t(Check), 4),
                                       sp(1), MedVar::makeConst(16, 8)}),
                                   0);
    markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(save(Func).PrologueSave, Check == Intrinsic::RequireAligned);
  }
}

TEST_P(MedPrologueSaves, ABarrierOnTheSaveReadsNothingOfIt) {
  // MSVC makes a barrier of the stack's top: `push rbx; lock or [rsp], 0`.
  // One that changes the word, or whose result is read, is an access.
  enum class Atomic { Barrier, Changes, IsRead };
  for (Atomic Kind : {Atomic::Barrier, Atomic::Changes, Atomic::IsRead}) {
    SCOPED_TRACE(int(Kind));
    MedVar Old = temp(30);
    Old.Size = 4;
    MedOp Add = op(NdOp::ATOMIC_ADD, Old,
                   {sp(1), MedVar::makeConst(Kind == Atomic::Changes, 4)});
    Add.MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
    MedFunc Func = handsOutTheSave(Add, 0);
    if (Kind == Atomic::IsRead) {
      auto &Ops = Func.Blocks.front().Ops;
      Ops.insert(Ops.begin() + 7, op(NdOp::STORE, none(), {rcx(0), Old}));
    }
    markStackAccesses(Func, Arch::X64, BinaryFormat::COFF);
    EXPECT_EQ(save(Func).PrologueSave, Kind == Atomic::Barrier);
  }
}

TEST(SourceStackSpills, GoCodeSavesTheRegistersAWriteBarrierKeeps) {
  // A Go function keeps no register but the stack and frame pointers for its
  // caller, and a write barrier every one but its result.
  constexpr va_t Entry = 0x1000;
  for (bool Barrier : {false, true}) {
    SCOPED_TRACE(Barrier);
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::ELF;
    GoModuleInfo Module;
    Module.RegisterArguments = true;
    Module.GoCode = {{Entry, Entry + 0x100}};
    if (Barrier) {
      GoWriteBarrier Buffer;
      Buffer.Entry = Entry;
      Buffer.Kind = GoWriteBarrierKind::Buffer;
      Module.WriteBarriers = {Buffer};
    }
    Image.ExceptionMetadata.GoModule = std::move(Module);
    MedFunc Func = pushedRbx();
    markSourceStackAccesses(Func, Arch::X64, BinaryFormat::ELF,
                            StackEntryKind::Call, &Image);
    EXPECT_EQ(save(Func).PrologueSave, Barrier);

    // The same word at the call's stack pointer can be an argument.
    // The entry pass runs before call recovery can prove otherwise.
    for (NdOp Call : {NdOp::CALL, NdOp::INDIR_CALL}) {
      SCOPED_TRACE(static_cast<int>(Call));
      MedFunc Caller = pushedRbx();
      auto &Ops = Caller.Blocks.front().Ops;
      Ops.insert(
          Ops.begin() + 6,
          op(Call, none(),
             {Call == NdOp::CALL ? MedVar::makeConst(0x3000, 8) : rcx(0)}));
      markSourceStackAccesses(Caller, Arch::X64, BinaryFormat::ELF,
                              StackEntryKind::Call, &Image);
      EXPECT_FALSE(save(Caller).PrologueSave);
    }
  }
}

/// `mov [rsp + Home], rcx` at the entry of a function that never reads its
/// first argument, then a call that receives \p Passed.
MedFunc homesFirstArgument(uint64_t Home, CallingConv Convention,
                           MedVar Passed = MedVar::makeConst(0, 8)) {
  MedFunc Func = homeSlotRbx(Convention);
  auto &Ops = Func.Blocks[0].Ops;
  Ops.resize(5);
  Ops[3].Inputs[1] = MedVar::makeConst(Home, 8);
  Ops[4].Inputs[1] = rcx(0);
  Ops.push_back(op(NdOp::CALL, none(), {MedVar::makeConst(0x3000, 8), Passed}));
  Ops.push_back(op(NdOp::RETURN, none(), {MedVar::makeConst(0, 8)}));
  return Func;
}

TEST_P(MedPrologueSaves, AnUnreadArgumentInItsHomeSlotIsNoStore) {
  const auto LeftOut = [&](MedFunc Func) {
    markStackAccesses(Func, Arch::X64,
                      Func.CC == CallingConv::Win64 ? BinaryFormat::COFF
                                                    : BinaryFormat::ELF);
    return save(Func).PrologueSave;
  };
  const MedFunc Unread = homesFirstArgument(8, CallingConv::Win64);
  EXPECT_TRUE(LeftOut(Unread));
  // The home slot of another argument is storage the body uses.
  EXPECT_FALSE(LeftOut(homesFirstArgument(16, CallingConv::Win64)));
  // A parameter has a value to store, and a va_list walks to the slot.
  MedFunc Declared = Unread;
  Declared.Params = {rcx(0)};
  EXPECT_FALSE(LeftOut(Declared));
  EXPECT_FALSE(LeftOut(homesFirstArgument(8, CallingConv::Win64, temp(11))));
  // System V hands a callee no home slots.
  EXPECT_FALSE(LeftOut(homesFirstArgument(8, CallingConv::SysV_AMD64)));
}

} // namespace
