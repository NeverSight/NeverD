//===- MedBodyBuilder.h - MedIR functions for unit tests --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Builds a small x64 function in MedIR, one operation after another, and an
/// image for it with one segment each of code, constants and variables.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LIFT_CORE_MEDBODYBUILDER_H
#define NEVERD_UNITTESTS_LIFT_CORE_MEDBODYBUILDER_H

#include "neverd/Common.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>

namespace neverd::med_body {

inline constexpr va_t Entry = 0x140001000;
inline constexpr va_t Constants = 0x140002000;
inline constexpr va_t Variables = 0x140003000;

inline MedVar reg(int Id, uint64_t RegOff, int Version) {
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

inline const MedVar StackPointer = reg(kSP, reg::RSP, 0);
inline const MedVar FramePointer = reg(kFP, reg::RBP, 0);
/// The first two arguments of a Win64 function.
inline const MedVar First =
    reg(kFirst, getTargetRegInfo(Arch::X64).Win64ParamRegs[0], 0);
inline const MedVar Second =
    reg(kSecond, getTargetRegInfo(Arch::X64).Win64ParamRegs[1], 0);

inline MedVar number(uint64_t Value) { return MedVar::makeConst(Value, 8); }

inline MedVar none() {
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

inline Segment segment(va_t VA, SegmentFlags Flags) {
  Segment Result;
  Result.VA = VA;
  Result.Size = Result.FileSz = 0x1000;
  Result.Data.assign(0x1000, 0);
  Result.Flags = Flags;
  return Result;
}

inline BinaryImage image(BinaryFormat Format = BinaryFormat::COFF) {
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

} // namespace neverd::med_body

#endif // NEVERD_UNITTESTS_LIFT_CORE_MEDBODYBUILDER_H
