//===- MedSavedArgumentRegisters.cpp - ARM registers only saved -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The AAPCS argument registers a function only saves.  A save alone supplies
/// no evidence of an argument: MSVC ARM pushes r3 beside its callee-saved
/// registers to keep the stack 8-byte aligned and pops it back unread
/// (`push {r3, r4, r11, lr}` ... `pop {r3, r4, r11, pc}`), reserves words for
/// its locals with `push {r2, r3, ...}` and writes them before it reads them,
/// and its /Od code homes argument registers it never reads back.  Such a
/// register's incoming value reaches nothing the function does, nor do the
/// stores that save it, which go.  A register a call reads is a forwarded
/// argument, which call recovery adds where the callee takes it.  A filter
/// or a termination handler the runtime runs out of line reads its parent's
/// frame too, through the frame registers the unwinder restores, anywhere in
/// its protected range: a byte one reads that no store has overwritten there
/// is read.  Where one may reach the frame some other way, or the function
/// has C++'s catch and unwind funclets or an unknown routine's, the
/// initial argument recovery preserves the register. Source preparation
/// can revisit it after call operands and the return width have settled.
///
//===----------------------------------------------------------------------===//

#include "../../pass/MedEntryStackOffsets.h"
#include "../MedABIPassDetail.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/SEHArm32Cookie.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedMsvcThrowInfo.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARMFH3Frame.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/ExceptionEncoding.h"
#include "neverd/loader/ExceptionPersonality.h"
#include "neverd/loader/ExceptionWindowsEH.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd::med_calling_conv_detail {

namespace {
/// Whether \p Op only moves the bytes of its inputs.
bool carries(const MedOp &Op) {
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::SUBBYTES:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::CONCAT:
    return true;
  default:
    return false;
  }
}

bool isCall(const MedOp &Op) {
  return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
}

/// What a handler the runtime runs out of line reads of its parent's frame:
/// the bytes, by entry-SP displacement, and the protected range in which it
/// may run.
struct HandlerRead {
  ExceptionAddressRange Range;
  int64_t Begin = 0;
  int64_t End = 0;
  bool Write = false;
};

bool callsLocalUnwind(const BinaryImage &Img, const LowOp &Op) {
  return Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
         isLowSEHLocalUnwindCallee(Img, static_cast<va_t>(Op.Inputs[0].Offset));
}

/// What the handler the runtime runs out of line at \p Entry, in the
/// protected range \p Range, reads of the frame of \p Parent, appended to
/// \p Reads.  It reaches that frame through the callee-saved registers the
/// unwinder restores to frame addresses (MedFunc::SEHFuncletRegisters), by
/// loads and stores at those registers plus constants, which nothing writes;
/// a register the unwinder restores to what the function was entered with
/// addresses its caller's memory at nonnegative distances, and one restored
/// to a constant any memory but the frame.  False where the handler may
/// reach the frame some other way: a frame address going anywhere but such
/// a load's or store's address or, in an argument register, to a local
/// unwind, which runs the parent's own termination handlers; or a value the
/// runtime or the parent left in a register (the establisher frame, another
/// argument register, a callee-saved register restored to no known value)
/// used for anything but a save on the handler's own stack, read back from
/// there as the same.  A call takes only the arguments the handler places,
/// which no source can make the establisher frame.
bool handlerFrameReads(const MedFunc &Parent, const BinaryImage &Img,
                       const std::map<va_t, const LowFunc *> *Bodies,
                       va_t Entry, const ExceptionAddressRange &Range,
                       std::vector<HandlerRead> &Reads) {
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  const uint64_t Word = TRI.PointerSize;
  const auto Base = [&](uint64_t Offset) { return Offset - Offset % Word; };
  const uint64_t SP = Base(TRI.StackPointer);
  // The callee-saved registers the unwinder restores: to a frame address,
  // or to a value addressing what the frame is not.
  enum class Addresses : uint8_t { Caller, Anything };
  std::map<uint64_t, int64_t> Frame;
  std::map<uint64_t, Addresses> Elsewhere;
  if (const auto Found = Parent.SEHFuncletRegisters.find(Entry);
      Found != Parent.SEHFuncletRegisters.end())
    for (const auto &[Register, Value] : Found->second)
      switch (Value.ValueKind) {
      case SEHFuncletRegisterValue::Kind::EntryStackOffset:
        Frame.emplace(Base(Register), Value.Offset);
        break;
      case SEHFuncletRegisterValue::Kind::EntryRegister:
      case SEHFuncletRegisterValue::Kind::EntryArgument:
        Elsewhere.emplace(Base(Register), Addresses::Caller);
        break;
      case SEHFuncletRegisterValue::Kind::Constant:
        Elsewhere.emplace(Base(Register), Addresses::Anything);
        break;
      }
  // What the handler is entered with beside the exception pointers or the
  // abnormal flag in the first argument register: the other argument
  // registers, the scratch register, and the callee-saved registers no
  // frame address is known for.
  std::set<uint64_t> Left;
  const llvm::ArrayRef<uint64_t> Arguments =
      TRI.integerParamRegs(BinaryFormat::COFF);
  for (size_t I = 1; I < Arguments.size(); ++I)
    Left.insert(Base(Arguments[I]));
  Left.insert(Base(armreg::R12));
  for (uint64_t Register = armreg::R4; Register <= armreg::R11;
       Register += Word)
    if (!Frame.count(Base(Register)) && TRI.isCalleeSaveReg(Register))
      Left.insert(Base(Register));

  // The handler's code, and where each part goes: the blocks of the body
  // the pipeline lifted, whose tables it resolved, or else its instructions,
  // each decoded once.
  struct Unit {
    std::vector<LowOp> Ops;
    std::vector<va_t> Succs;
  };
  std::map<va_t, Unit> Units;
  std::vector<va_t> Work;
  const LowFunc *Body = nullptr;
  if (Bodies)
    if (const auto Found = Bodies->find(Entry); Found != Bodies->end())
      Body = Found->second;
  if (Body && !Body->Blocks.empty() &&
      Body->Blocks.front().StartAddr == Entry) {
    const auto StartOf = [&](int Id) -> std::optional<va_t> {
      if (Id < 0 || static_cast<size_t>(Id) >= Body->Blocks.size())
        return std::nullopt;
      return Body->Blocks[Id].StartAddr;
    };
    for (const LowBlock &Block : Body->Blocks) {
      Unit U;
      U.Ops = Block.Ops;
      for (const LowOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::INDIR_BR &&
            llvm::none_of(Body->JumpTables, [&](const JumpTable &Table) {
              return Table.InsnAddr == Op.Addr && !Table.AnalysisOnly;
            }))
          return false;
      for (const int Succ : Block.Succs) {
        const auto Start = StartOf(Succ);
        if (!Start)
          return false;
        U.Succs.push_back(*Start);
      }
      for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs) {
        const auto Start = StartOf(Edge.BlockId);
        if (!Start)
          return false;
        U.Succs.push_back(*Start);
      }
      Units.emplace(Block.StartAddr, std::move(U));
    }
  } else {
    Decoder Dec;
    if (!Dec.init(Img))
      return false;
    Work.push_back(Entry);
    size_t Budget = limits::kMaxSEHEstablisherFrameWork;
    while (!Work.empty()) {
      const va_t At = Work.back();
      Work.pop_back();
      if (Units.count(At))
        continue;
      if (!Budget--)
        return false;
      const Segment *Seg = Img.getSegmentFor(At);
      if (!Seg || At - Seg->VA >= Seg->Data.size() || !Dec.selectMode(Img, At))
        return false;
      const size_t Offset = static_cast<size_t>(At - Seg->VA);
      DecodedExecutionUnit Decoded;
      const int Size = Dec.decodeUnitForLift(
          Seg->Data.data() + Offset, Seg->Data.size() - Offset, At, Decoded);
      if (Size <= 0 || Decoded.HasDelaySlot)
        return false;
      Unit U;
      try {
        Dec.liftUnitToLow(Decoded, U.Ops);
      } catch (const UnliftedInstruction &) {
        return false;
      }
      bool FallsThrough = true;
      for (const LowOp &Op : U.Ops) {
        if (Op.Opcode == NdOp::RETURN) {
          FallsThrough = false;
        } else if (Op.Opcode == NdOp::INDIR_BR) {
          return false;
        } else if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
          if (!Op.NumInputs || !Op.Inputs[0].isConst())
            return false;
          U.Succs.push_back(Op.Inputs[0].Offset);
          if (Op.Opcode == NdOp::BRANCH)
            FallsThrough = false;
        }
      }
      if (FallsThrough)
        U.Succs.push_back(At + static_cast<va_t>(Size));
      for (const va_t Succ : U.Succs)
        Work.push_back(Succ);
      Units.emplace(At, std::move(U));
    }
  }
  if (!Units.count(Entry))
    return false;

  // On some way to each instruction: what may hold a value the handler was
  // entered with, in a register or a word of its own stack, and which
  // register may hold a frame address; on every way, which restored register
  // still holds what it was restored to; and where the handler's own stack
  // pointer stands.
  struct State {
    int64_t Stack = 0;
    std::set<uint64_t> Registers;
    std::set<int64_t> Slots;
    std::set<uint64_t> FrameHeld;
    std::set<uint64_t> Restored;
  };
  std::set<uint64_t> Restored;
  for (const auto &[Register, Kind] : Elsewhere)
    Restored.insert(Register);
  std::map<va_t, State> In;
  In.emplace(Entry, State{0, Left, {}, {}, Restored});
  Work.assign(1, Entry);
  while (!Work.empty()) {
    const va_t At = Work.back();
    Work.pop_back();
    State S = In.at(At);
    // Within the unit: temporaries holding a frame address, an address on
    // the handler's own stack, or one a restored register makes elsewhere,
    // with how far it is from that register.
    std::map<uint64_t, int64_t> FrameTemps, StackTemps;
    std::map<uint64_t, std::pair<Addresses, int64_t>> ElsewhereTemps;
    const auto FrameAt = [&](const NdVar &V) -> std::optional<int64_t> {
      if (V.isTemp()) {
        const auto Found = FrameTemps.find(V.Offset);
        return Found == FrameTemps.end() ? std::nullopt
                                         : std::optional(Found->second);
      }
      if (V.isReg() && V.Size == Word)
        if (const auto Found = Frame.find(Base(V.Offset)); Found != Frame.end())
          return Found->second;
      return std::nullopt;
    };
    const auto StackAt = [&](const NdVar &V) -> std::optional<int64_t> {
      if (V.isTemp()) {
        const auto Found = StackTemps.find(V.Offset);
        return Found == StackTemps.end() ? std::nullopt
                                         : std::optional(Found->second);
      }
      if (V.isReg() && Base(V.Offset) == SP)
        return S.Stack;
      return std::nullopt;
    };
    const auto ElsewhereAt =
        [&](const NdVar &V) -> std::optional<std::pair<Addresses, int64_t>> {
      if (V.isTemp()) {
        const auto Found = ElsewhereTemps.find(V.Offset);
        return Found == ElsewhereTemps.end() ? std::nullopt
                                             : std::optional(Found->second);
      }
      if (V.isReg() && V.Size == Word && S.Restored.count(Base(V.Offset)))
        if (const auto Found = Elsewhere.find(Base(V.Offset));
            Found != Elsewhere.end())
          return std::pair(Found->second, int64_t{0});
      return std::nullopt;
    };
    const auto Step = [](const LowOp &Op) -> std::optional<int64_t> {
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
        return 0;
      if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
          Op.NumInputs == 2 && Op.Inputs[1].isConst())
        return (Op.Opcode == NdOp::INT_ADD ? 1 : -1) *
               static_cast<int64_t>(Op.Inputs[1].Offset);
      return std::nullopt;
    };
    for (const LowOp &Op : Units.at(At).Ops) {
      const bool Memory = Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE;
      std::optional<int64_t> Slot;
      if (Memory && Op.NumInputs >= 1)
        Slot = StackAt(Op.Inputs[0]);
      const std::optional<int64_t> By = Step(Op);
      bool LeftValue = false;
      bool HoldsFrame = false;
      // What the op's temporary output holds, from its inputs.
      std::optional<int64_t> NewFrame, NewStack;
      std::optional<std::pair<Addresses, int64_t>> NewElsewhere;
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const NdVar &Input = Op.Inputs[I];
        if (Input.isConst())
          continue;
        if (const auto Frame = FrameAt(Input)) {
          if (Memory && I == 0) {
            if (Op.Opcode == NdOp::LOAD)
              Reads.push_back({Range, *Frame, *Frame + Op.Output.Size});
            else if (Op.NumInputs == 2)
              Reads.push_back(
                  {Range, *Frame, *Frame + Op.Inputs[1].Size, true});
            continue;
          }
          if (By && I == 0) {
            if (Op.Output.isTemp())
              NewFrame = *Frame + *By;
            else if (Op.Output.isReg())
              HoldsFrame = true;
            else
              return false;
            continue;
          }
          return false;
        }
        if (const auto Other = ElsewhereAt(Input)) {
          const bool Reach = Other->first == Addresses::Anything;
          if (Memory && I == 0 && (Reach || Other->second >= 0))
            continue;
          if (By && I == 0 && Op.Output.isTemp()) {
            NewElsewhere = std::pair(Other->first, Other->second + *By);
            continue;
          }
        }
        if (Input.isReg() && S.FrameHeld.count(Base(Input.Offset)))
          return false;
        // A value the handler was entered with goes only to its own stack.
        if (Input.isReg() && S.Registers.count(Base(Input.Offset))) {
          if (Op.Opcode == NdOp::STORE && I == 1 && Slot) {
            LeftValue = true;
            continue;
          }
          return false;
        }
      }
      // What the op makes of the stack pointer.
      if (Op.Output.isTemp() && By && Op.NumInputs >= 1)
        if (const auto Stack = StackAt(Op.Inputs[0]))
          NewStack = *Stack + *By;
      if (Op.Output.isTemp()) {
        const uint64_t Out = Op.Output.Offset;
        FrameTemps.erase(Out);
        StackTemps.erase(Out);
        ElsewhereTemps.erase(Out);
        if (NewFrame)
          FrameTemps[Out] = *NewFrame;
        if (NewStack)
          StackTemps[Out] = *NewStack;
        if (NewElsewhere)
          ElsewhereTemps[Out] = *NewElsewhere;
      }
      if (Op.Opcode == NdOp::STORE && Slot) {
        for (int64_t Byte = *Slot; Byte < *Slot + Op.Inputs[1].Size; ++Byte)
          if (LeftValue)
            S.Slots.insert(Byte);
          else
            S.Slots.erase(Byte);
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        // A frame address goes in an argument register only to a local
        // unwind.
        if (llvm::any_of(
                Arguments,
                [&](uint64_t R) { return S.FrameHeld.count(Base(R)) != 0; }) &&
            !callsLocalUnwind(Img, Op))
          return false;
        for (const uint64_t Argument : Arguments) {
          S.Registers.erase(Base(Argument));
          S.FrameHeld.erase(Base(Argument));
        }
        S.Registers.erase(Base(armreg::R12));
        S.FrameHeld.erase(Base(armreg::R12));
      }
      if (Op.Opcode == NdOp::RETURN &&
          llvm::any_of(S.FrameHeld,
                       [&](uint64_t R) { return TRI.isCalleeSaveReg(R); }))
        return false;
      if (Op.Output.isReg()) {
        const uint64_t Out = Base(Op.Output.Offset);
        if (Frame.count(Out))
          return false;
        S.Restored.erase(Out);
        if (Out == SP) {
          const auto Stack =
              Op.NumInputs ? StackAt(Op.Inputs[0]) : std::optional<int64_t>();
          if (!Stack || !By)
            return false;
          S.Stack = *Stack + *By;
        } else {
          // A load of a word the handler saved there is that value again.
          bool Reloaded = false;
          if (Op.Opcode == NdOp::LOAD && Slot)
            for (int64_t Byte = *Slot; Byte < *Slot + Op.Output.Size; ++Byte)
              Reloaded |= S.Slots.count(Byte) != 0;
          if (Reloaded)
            S.Registers.insert(Out);
          else
            S.Registers.erase(Out);
          if (HoldsFrame)
            S.FrameHeld.insert(Out);
          else
            S.FrameHeld.erase(Out);
        }
      }
    }
    for (const va_t Succ : Units.at(At).Succs) {
      const auto [It, Inserted] = In.try_emplace(Succ, S);
      if (Inserted) {
        Work.push_back(Succ);
        continue;
      }
      State &Next = It->second;
      if (Next.Stack != S.Stack)
        return false;
      const size_t Before = Next.Registers.size() + Next.Slots.size() +
                            Next.FrameHeld.size() + Next.Restored.size();
      Next.Registers.insert(S.Registers.begin(), S.Registers.end());
      Next.Slots.insert(S.Slots.begin(), S.Slots.end());
      Next.FrameHeld.insert(S.FrameHeld.begin(), S.FrameHeld.end());
      for (auto R = Next.Restored.begin(); R != Next.Restored.end();)
        R = S.Restored.count(*R) ? std::next(R) : Next.Restored.erase(R);
      if (Next.Registers.size() + Next.Slots.size() + Next.FrameHeld.size() +
              Next.Restored.size() !=
          Before)
        Work.push_back(Succ);
    }
  }
  return true;
}
} // namespace

namespace {
/// Read evidence that needs the final source call operands. A callee can
/// borrow the address of one word of its caller's frame. Track that pointer
/// through SSA moves, private homes and the restored frame of an SEH
/// callback. Any other use, including an offset or another call, stops the
/// proof. A return may still carry the pointer: its caller must ignore it.
class WordBorrows {
  static constexpr uint16_t Word = sizeof(uint32_t);
  const BinaryImage &Image;
  const std::map<va_t, const MedFunc *> &Callees;
  size_t Remaining = limits::ir::kSourceFrameBorrowWork;
  std::map<va_t, bool> Summaries;

  bool charge(size_t Cost) {
    if (Cost > Remaining)
      return false;
    Remaining -= Cost;
    return true;
  }

  bool inspect(const MedFunc &F, std::set<int64_t> &Homes,
               const std::map<uint64_t, SEHFuncletRegisterValue> *Restored) {
    if (!F.CompleteLiftCoverage || F.SkippedSSA || F.AnalysisOnly ||
        !F.UnsafeIndirectBranchAddresses.empty() || F.Blocks.empty() ||
        F.Blocks.front().StartAddr != F.Entry || F.HasUnresolvedSEHFrame ||
        F.IsVariadic || Image.functionHasBytePatch(F.Entry) ||
        !charge(F.Blocks.size() + F.CallInfos.size()))
      return false;
    MedEntryStackOffsets Offsets(F, Arch::ARM, BinaryFormat::COFF);
    std::map<ValueKey, int64_t> Frame;
    ValueSet Pointer;
    if (!Restored) {
      if (F.Params.empty() || F.Params.front().RegOff != armreg::R0 ||
          F.SourceParametersBound || !F.IntegerArgumentRegisters.empty())
        return false;
      for (const auto &V : entryValuesOf(F, armreg::R0, Word))
        Pointer.insert(valueKey(V));
      Pointer.insert(valueKey(F.Params.front()));
    } else {
      for (const auto &[Reg, Value] : *Restored)
        if (Value.ValueKind == SEHFuncletRegisterValue::Kind::EntryStackOffset)
          for (const auto &Op : F.Blocks.front().Ops)
            if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == Reg &&
                !Op.Output.SSAVer)
              Frame.emplace(valueKey(Op.Output), Value.Offset);
      if (Frame.empty()) {
        // A constant filter may use neither the establisher frame nor
        // any of the restored registers. Only its own private stack can
        // then be read and only constants can leave it through a call.
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::LOAD) {
              const auto At =
                  Op.NumInputs ? Offsets.query(Op.Inputs[0]) : std::nullopt;
              if (!At || *At < -static_cast<int64_t>(F.FrameSize) ||
                  *At + Op.Output.Size > 0)
                return false;
            }
        for (const auto &Call : F.CallInfos)
          if (Call.IsIndirect || llvm::any_of(Call.Args, [](const auto &Arg) {
                return !Arg.isConst();
              }))
            return false;
      }
    }
    const auto Address = [&](const MedVar &V) -> std::optional<int64_t> {
      if (V.isConst())
        return std::nullopt;
      if (!Restored)
        return Offsets.query(V);
      auto It = Frame.find(valueKey(V));
      return It == Frame.end() ? std::nullopt : std::optional(It->second);
    };
    const auto Points = [&](const MedVar &V) {
      return !V.isConst() && V.Size && Pointer.contains(valueKey(V));
    };
    bool Changed;
    do {
      Changed = false;
      for (const auto &B : F.Blocks) {
        if (!charge(B.Phis.size() + B.Ops.size() + 1))
          return false;
        for (const auto &Phi : B.Phis) {
          if (!charge(Phi.Args.size()))
            return false;
          if ((Phi.ExceptionalEntry && Points(*Phi.ExceptionalEntry)) ||
              llvm::any_of(Phi.Args,
                           [&](const auto &A) { return Points(A.second); }))
            Changed |= Pointer.insert(valueKey(Phi.Output)).second;
        }
        for (const auto &Op : B.Ops) {
          if (Op.MemoryOrdering != NdMemoryOrdering::None ||
              Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
              Op.Opcode == NdOp::INTRINSIC || !Op.IntrinsicOutputs.empty())
            return false;
          if (Restored && Op.NumInputs && !Op.Inputs[0].isConst()) {
            if (auto At = Address(Op.Inputs[0])) {
              if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
                Changed |= Frame.emplace(valueKey(Op.Output), *At).second;
              else if ((Op.Opcode == NdOp::INT_ADD ||
                        Op.Opcode == NdOp::INT_SUB) &&
                       Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
                       Op.Inputs[1].ConstVal <= UINT32_MAX)
                Changed |=
                    Frame
                        .emplace(valueKey(Op.Output),
                                 *At + (Op.Opcode == NdOp::INT_ADD ? 1 : -1) *
                                           static_cast<int64_t>(
                                               Op.Inputs[1].ConstVal))
                        .second;
            }
          }
          if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 && !Homes.empty()) {
            if (auto At = Address(Op.Inputs[0])) {
              const auto It = Homes.lower_bound(*At - Word + 1);
              if (It != Homes.end() && *It < *At + Op.Output.Size) {
                if (*It != *At || Op.Output.Size != Word)
                  return false;
                Changed |= Pointer.insert(valueKey(Op.Output)).second;
              }
            }
          }
          for (unsigned I = 0; I < Op.NumInputs; ++I) {
            if (!Points(Op.Inputs[I]))
              continue;
            if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                Op.Output.Size == Word) {
              Changed |= Pointer.insert(valueKey(Op.Output)).second;
              continue;
            }
            if (I == 0 &&
                ((Op.Opcode == NdOp::LOAD && Op.Output.Size <= Word) ||
                 (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
                  Op.Inputs[1].Size <= Word)))
              continue;
            if (Op.Opcode == NdOp::STORE && I == 1 && !Restored &&
                Op.Inputs[1].Size == Word) {
              if (auto At = Address(Op.Inputs[0]);
                  At && *At <= -Word &&
                  *At >= -static_cast<int64_t>(F.FrameSize) && !(*At % Word)) {
                Changed |= Homes.insert(*At).second;
                continue;
              }
            }
            return false;
          }
        }
      }
    } while (Changed);
    // The address of a slot containing a borrowed pointer gives its
    // observer the same pointer. Check escapes after finding all spills,
    // including those that precede a store on a different incoming edge.
    for (const auto &Call : F.CallInfos)
      for (const auto &[I, Arg] : llvm::enumerate(Call.Args)) {
        if (Points(Arg))
          return false;
        if (Homes.empty())
          continue;
        const auto At = Address(Arg);
        if (!At)
          continue;
        // A finally receives the establisher frame as its second
        // argument. checkWord inspects that very handler separately.
        // A jump out of it gives the same frame back to the runtime.
        if (*At != 0 || Call.IsIndirect)
          return false;
        if (Restored && I == 0 &&
            isLowSEHLocalUnwindCallee(Image, Call.TargetAddr))
          continue;
        if (!Restored && I == 1 && F.ExceptionMetadata &&
            F.ExceptionMetadata->SEH &&
            llvm::any_of(F.ExceptionMetadata->SEH->Scopes,
                         [&](const SEHScopeRecord &Scope) {
                           return Scope.Kind == SEHScopeKind::Finally &&
                                  Scope.FilterOrFinallyVA == Call.TargetAddr;
                         }))
          continue;
        return false;
      }
    if (!Homes.empty())
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
              Address(Op.Inputs[1]))
            return false;
    return true;
  }

public:
  WordBorrows(const BinaryImage &Image,
              const std::map<va_t, const MedFunc *> &Callees)
      : Image(Image), Callees(Callees) {}

  bool readsOneWord(va_t Target) {
    auto [It, New] = Summaries.try_emplace(Target, false);
    if (New)
      It->second = checkWord(Target);
    return It->second;
  }

  bool checkWord(va_t Target) {
    const auto It = Callees.find(Target);
    if (It == Callees.end())
      return false;
    const auto &F = *It->second;
    std::set<int64_t> Homes;
    if (!inspect(F, Homes, nullptr))
      return false;
    const auto &EH = F.ExceptionMetadata;
    if (!EH)
      return true;
    if (EH->ParseStatus != ExceptionParseStatus::Complete || EH->Cxx ||
        (EH->Personality != ExceptionPersonality::None && !EH->SEH))
      return false;
    if (!EH->SEH)
      return true;
    std::set<va_t> Checked;
    for (const auto &Scope : EH->SEH->Scopes) {
      const auto Entry = Scope.FilterOrFinallyVA;
      if (Scope.Kind == SEHScopeKind::CatchAll || !Checked.insert(Entry).second)
        continue;
      const auto Handler = Callees.find(Entry);
      const auto Registers = F.SEHFuncletRegisters.find(Entry);
      if (Scope.ParseStatus != ExceptionParseStatus::Complete ||
          Handler == Callees.end() ||
          Registers == F.SEHFuncletRegisters.end() ||
          !inspect(*Handler->second, Homes, &Registers->second))
        return false;
    }
    return true;
  }
  // A cleanup the linker did not enter in .pdata may be exactly a move
  // from the frame register and a tail transfer to a destructor.
  bool cleanupThunk(va_t At, int64_t Base) {
    Decoder Dec;
    if (!Dec.init(Image))
      return false;
    bool Moved = false;
    for (unsigned I : {0u, 1u}) {
      const auto *Seg = Image.getSegmentFor(At);
      if (!Seg || !Seg->isExecutable() || At - Seg->VA >= Seg->Data.size() ||
          !Dec.selectMode(Image, At))
        return false;
      const auto Offset = At - Seg->VA;
      DecodedExecutionUnit Unit;
      const int Size = Dec.decodeUnitForLift(
          Seg->Data.data() + Offset, Seg->Data.size() - Offset, At, Unit);
      if (Size <= 0 || Unit.HasDelaySlot || Image.hasBytePatchIn(At, Size))
        return false;
      std::vector<LowOp> Ops;
      try {
        Dec.liftUnitToLow(Unit, Ops);
      } catch (const UnliftedInstruction &) {
        return false;
      }
      for (const auto &Op : Ops) {
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
          if (Op.Output == NdVar::reg(armreg::PC, Word) &&
              Op.Inputs[0].isConst())
            continue;
          if (!I && !Moved && Op.Output == NdVar::reg(armreg::R0, Word) &&
              Op.Inputs[0] == NdVar::reg(armreg::R7, Word)) {
            Moved = true;
            continue;
          }
        }
        if (!I && !Moved && Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
            Op.Output == NdVar::reg(armreg::R0, Word) &&
            Op.Inputs[0] == NdVar::reg(armreg::R7, Word) &&
            Op.Inputs[1].isConst() && Base <= -3 * static_cast<int64_t>(Word) &&
            Op.Inputs[1].Offset <= static_cast<uint64_t>(-Base - 3 * Word)) {
          Moved = true;
          continue;
        }
        if (!I && Moved && Op.Output.isReg() && Op.Output.Size == 1 &&
            Op.Output.Offset >= armreg::NFLAG &&
            Op.Output.Offset <= armreg::VFLAG &&
            (Op.Opcode == NdOp::INT_EQUAL || Op.Opcode == NdOp::INT_SLESS ||
             Op.Opcode == NdOp::INT_CARRY || Op.Opcode == NdOp::INT_SOVF))
          continue;
        if (I && Moved && &Op == &Ops.back() && Op.Opcode == NdOp::BRANCH &&
            Op.NumInputs == 1 && Op.Inputs[0].isConst())
          return readsOneWord(Op.Inputs[0].Offset);
        return false;
      }
      At += static_cast<va_t>(Size);
    }
    return false;
  }

  // A straight-line catch or cleanup reaches its parent's locals through
  // the r7 established in the protected prologue. Admit fixed addresses,
  // the checked byte subscript and the word the runtime binds by reference.
  bool localAccesses(va_t Entry, int64_t Base, int64_t Object, uint64_t Mask,
                     bool Cleanup, bool ProjectedCleanup = false) {
    const auto It = Callees.find(Entry);
    if (It == Callees.end())
      return Cleanup && cleanupThunk(Entry, Base);
    const MedFunc &F = *It->second;
    if (F.Blocks.empty() || F.Blocks.front().StartAddr != Entry ||
        !F.CompleteLiftCoverage || F.SkippedSSA || F.AnalysisOnly ||
        F.HasUnresolvedSEHFrame || !F.UnsafeIndirectBranchAddresses.empty() ||
        Image.functionHasBytePatch(Entry) || !charge(F.Blocks.size()))
      return false;
    constexpr int64_t Index = -2 * static_cast<int64_t>(Word);
    MedEntryStackOffsets Stack(F, Arch::ARM, BinaryFormat::COFF);
    std::map<ValueKey, int64_t> Addresses;
    ValueSet Indices, Bytes, References;
    std::map<ValueKey, va_t> Literal;
    const auto Address = [&](const MedVar &V) -> std::optional<int64_t> {
      if (V.isConst())
        return std::nullopt;
      if (V.Kind == MedVar::Reg && V.RegOff == armreg::R7 && !V.SSAVer)
        return Base;
      // For a certified direct thunk the only object argument is R7 +
      // a fixed displacement. Source projection seeds R7 from incoming
      // R1 and copy propagation can leave just that operand.
      if (ProjectedCleanup && V.Kind == MedVar::Reg && V.RegOff == armreg::R1 &&
          !V.SSAVer && V.Size == Word)
        return Base;
      const auto At = Addresses.find(valueKey(V));
      return At != Addresses.end() ? std::optional(At->second) : std::nullopt;
    };
    size_t Calls = 0;
    // Protected-range boundaries can split one straight-line chain.
    for (size_t I = 0; I < F.Blocks.size(); ++I) {
      const auto &B = F.Blocks[I];
      if (!charge(B.Ops.size()) || !B.Phis.empty() ||
          !B.ExceptionalSuccs.empty() || !B.ExceptionalPreds.empty() ||
          (I ? B.Preds.size() != 1 || B.Preds.front() != F.Blocks[I - 1].Id
             : !B.Preds.empty()) ||
          (I + 1 < F.Blocks.size()
               ? B.Succs.size() != 1 || B.Succs.front() != F.Blocks[I + 1].Id
               : !B.Succs.empty()))
        return false;
      for (const auto &Op : B.Ops) {
        if (Op.Opcode == NdOp::INTRINSIC || !Op.IntrinsicOutputs.empty() ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
          const bool Load = Op.Opcode == NdOp::LOAD;
          if (Op.NumInputs != (Load ? 1 : 2))
            return false;
          const auto &A = Op.Inputs[0];
          const unsigned N = Load ? Op.Output.Size : Op.Inputs[1].Size;
          if (!N || N > Word || (!Load && Address(Op.Inputs[1])))
            return false;
          if (const auto Offset = Address(A)) {
            if (*Offset < Base || *Offset + N > Index) {
              if (!Load || *Offset != Index || N != Word)
                return false;
              Indices.insert(valueKey(Op.Output));
            }
            if (Load && *Offset == Object && N == Word)
              References.insert(valueKey(Op.Output));
            continue;
          }
          if (Load && ((N == 1 && Bytes.contains(valueKey(A))) ||
                       References.contains(valueKey(A))))
            continue;
          if (const auto At = Stack.query(A);
              At && *At + N <= 0 && *At >= -static_cast<int64_t>(F.FrameSize))
            continue;
          if (Load && A.isConst() && Image.readVA(A.ConstVal, N))
            continue;
          if (const auto Lit = Literal.find(valueKey(A));
              Load && Lit != Literal.end() && Image.readVA(Lit->second, N))
            continue;
          return false;
        }
        if (isCall(Op)) {
          const auto *Call =
              F.findCall(B.Id, static_cast<int>(&Op - B.Ops.data()));
          if (!Cleanup || ++Calls != 1 || !Call || Call->IsIndirect ||
              Call->Args.size() != 1 || !Op.NumInputs ||
              !Op.Inputs[0].isConst() ||
              Op.Inputs[0].ConstVal != Call->TargetAddr)
            return false;
          auto At = Address(Call->Args[0]);
          if (!At || *At < Base || *At + Word > Index ||
              !readsOneWord(Call->TargetAddr))
            return false;
          continue;
        }
        if (!Op.Output.Size || !Op.NumInputs)
          continue;
        const auto Key = valueKey(Op.Output);
        if (Op.Addr == Entry && Op.OriginSeq < 0 &&
            Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == armreg::R7 &&
            Op.Output.Size == Word && Op.Inputs[0].Size == Word &&
            Op.Inputs[0].Kind == MedVar::Reg &&
            Op.Inputs[0].RegOff == armreg::R1 && !Op.Inputs[0].SSAVer &&
            ((Cleanup && ProjectedCleanup && Op.Opcode == NdOp::COPY &&
              Op.NumInputs == 1) ||
             (!Cleanup && F.ArmCxxLocalBytes && Op.Opcode == NdOp::INT_SUB &&
              Op.NumInputs == 2 && Op.Inputs[1].Size == Word &&
              Op.Inputs[1].isConst() &&
              Op.Inputs[1].ConstVal == F.ArmCxxLocalBytes &&
              Base == -int64_t(F.ArmCxxLocalBytes)))) {
          Addresses[Key] = Base;
          continue;
        }
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
          if (Op.Inputs[0].isConst())
            Literal[Key] = Op.Inputs[0].ConstVal;
          if (const auto At = Address(Op.Inputs[0]))
            Addresses[Key] = *At;
          for (auto *Set : {&Indices, &Bytes, &References})
            if (Set->contains(valueKey(Op.Inputs[0])))
              Set->insert(Key);
        } else if (Op.NumInputs == 2 && Op.Opcode == NdOp::INT_MULT &&
                   Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == 1 &&
                   Indices.contains(valueKey(Op.Inputs[0]))) {
          Indices.insert(Key);
        } else if (Op.NumInputs == 2 && Op.Opcode == NdOp::INT_ADD) {
          for (unsigned K : {0u, 1u})
            if (const auto At = Address(Op.Inputs[K])) {
              const auto &Other = Op.Inputs[1 - K];
              if (Other.isConst() && Other.ConstVal <= UINT32_MAX)
                Addresses[Key] = *At + static_cast<int64_t>(Other.ConstVal);
              else if (Indices.contains(valueKey(Other)) && *At >= Base &&
                       *At < Index && Mask < static_cast<uint64_t>(Index - *At))
                Bytes.insert(Key);
            }
        }
      }
    }
    return Calls == F.CallInfos.size() && !F.Blocks.back().Ops.empty() &&
           F.Blocks.back().Ops.back().Opcode == NdOp::RETURN;
  }

  bool cxxFrame(const MedFunc &Func, const LowFunc &Low, const MedOp &Store,
                uint64_t Mask, const MedCallInfo &Throw) {
    const auto &EH = *Func.ExceptionMetadata;
    const auto &Cxx = *EH.Cxx;
    if (EH.ParseStatus != ExceptionParseStatus::Complete ||
        EH.Encoding != ExceptionEncoding::ARM32Unpacked ||
        EH.CodeRange.Begin != Func.Entry || Cxx.HasDynamicStackAlignment ||
        Cxx.IsCatchFunclet || !Cxx.hasValidStateGraph() ||
        Cxx.TryBlocks.size() != 1 ||
        Cxx.TryBlocks.front().Handlers.size() != 1 || Low.Blocks.empty())
      return false;
    // Before the checked subscript is saved, no protected instruction
    // may transfer control to a handler using the index.
    for (const auto &State : Cxx.IPMap)
      if (State.IP <= Store.Addr && State.State >= 0)
        return false;
    const auto Descriptor =
        MsvcThrowInfoAddresses(Func, Image.getPointerSize()).address(Throw);
    if (!Descriptor)
      return false;
    const auto Type = coff_loader::armWordThrowType(Image, *Descriptor);
    const auto &Catch = Cxx.TryBlocks.front().Handlers.front();
    constexpr int64_t Index = -2 * static_cast<int64_t>(Word);
    const int64_t Object = Catch.CatchObjectOffset;
    // HT_IsConst | HT_IsReference. A by-value catch needs a separate
    // proof for the storage the runtime initializes.
    constexpr uint32_t ConstReference = 0x1 | 0x8;
    if (!Type || Catch.TypeDescriptorVA != *Type || Catch.ParentFrameOffset ||
        Catch.Adjectives != ConstReference || Object + Word > Index ||
        Store.Addr >= EH.CodeRange.End || Store.Addr < Func.Entry)
      return false;
    // The frame register is a copy of the body SP throughout the try.
    // A resumed path can now also expose the matching epilogue. Only the
    // certified POP restores the caller's R7, after all protected accesses.
    const auto Layout = Func.ArmCxxLocalBytes
                            ? coff_loader::thumbFH3SourceFrame(Image, EH)
                            : std::nullopt;
    std::optional<va_t> Established;
    for (const auto &B : Low.Blocks)
      for (const auto &Op : B.Ops) {
        if (Op.Output.isReg() && Op.Output.Offset == armreg::R7) {
          if (Established && Layout &&
              Layout->StackBytes == Func.ArmCxxLocalBytes &&
              B.EndAddr == EH.CodeRange.End && Op.Addr == Layout->RestoreR7 &&
              Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
              Op.Inputs[0].isTemp() && B.Ops.back().Opcode == NdOp::RETURN)
            continue;
          if (Established || &B != &Low.Blocks.front() ||
              Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
              Op.Inputs[0] != NdVar::reg(armreg::SP, Word) ||
              Op.Addr >= Store.Addr)
            return false;
          Established = Op.Addr;
        }
      }
    if (!Established)
      return false;
    MedEntryStackOffsets Frame(Func, Arch::ARM, BinaryFormat::COFF);
    std::optional<int64_t> Value;
    for (const auto &Op : Func.Blocks.front().Ops) {
      if (Op.Addr > *Established)
        break;
      if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == armreg::SP)
        Value = Frame.query(Op.Output);
    }
    if (!Value)
      return false;
    const int64_t Base = *Value;
    if (Base >= Index || Object < Base ||
        !localAccesses(Catch.HandlerVA, Base, Object, Mask, false))
      return false;
    for (const auto &Action : Cxx.UnwindMap)
      if (Action.ActionVA &&
          (Action.Kind != CxxUnwindAction::ActionKind::Direct ||
           !localAccesses(Action.ActionVA, Base, Object, Mask, true,
                          Layout && Base == -int64_t(Layout->StackBytes) &&
                              Layout->StackBytes == Func.ArmCxxLocalBytes)))
        return false;
    return true;
  }
};

/// The argument registers \p Func only saves. Collect their stores and
/// any extractions and entry copies used only by those stores in \p Dropped.
std::set<uint64_t> onlySaved(const MedFunc &Func, Arch TargetArch,
                             BinaryFormat Format, llvm::ArrayRef<uint64_t> Regs,
                             const BinaryImage *Image,
                             const std::map<va_t, const LowFunc *> *Bodies,
                             llvm::DenseSet<const MedOp *> &Dropped,
                             WordBorrows *Settled = nullptr) {
  std::set<uint64_t> Result;
  if (Func.Blocks.empty() || Regs.empty())
    return Result;
  // What the handlers the runtime runs out of line read of the frame.
  std::vector<HandlerRead> HandlerReads;
  // Those handlers, whose reads those are.
  std::set<va_t> OwnHandlers;
  if (const auto &EH = Func.ExceptionMetadata) {
    switch (EH->Personality) {
    case ExceptionPersonality::CxxFrameHandler3:
    case ExceptionPersonality::GSHandlerCheckEH:
      if (!Settled || !EH->Cxx || EH->SEH)
        return Result;
      break;
    case ExceptionPersonality::Unknown:
    case ExceptionPersonality::CxxFrameHandler4:
    case ExceptionPersonality::GSHandlerCheckEH4:
      return Result;
    default:
      break;
    }
    if (EH->Cxx &&
        (!Settled || !Bodies ||
         (EH->Personality != ExceptionPersonality::CxxFrameHandler3 &&
          EH->Personality != ExceptionPersonality::GSHandlerCheckEH)))
      return Result;
    if (EH->SEH)
      for (const SEHScopeRecord &Scope : EH->SEH->Scopes)
        if (Scope.Kind != SEHScopeKind::CatchAll) {
          if (!Image ||
              !handlerFrameReads(Func, *Image, Bodies, Scope.FilterOrFinallyVA,
                                 Scope.GuardedRange, HandlerReads))
            return Result;
          OwnHandlers.insert(Scope.FilterOrFinallyVA);
        }
  }
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  MedEntryStackOffsets Offsets(Func, TargetArch, Format);
  const auto FrameOffset = [&](const MedVar &V) -> std::optional<int64_t> {
    if (V.isConst())
      return std::nullopt;
    return Offsets.query(V);
  };
  const auto InArgumentRegister = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && llvm::is_contained(Regs, V.RegOff);
  };

  // Where each value is read.
  struct Read {
    const MedOp *Op = nullptr;
    unsigned Input = 0;
    const PhiNode *Phi = nullptr;
  };
  llvm::DenseMap<ValueKey, llvm::SmallVector<Read, 2>> Reads;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis) {
      for (const auto &[Pred, Arg] : Phi.Args)
        if (!Arg.isConst())
          Reads[valueKey(Arg)].push_back({nullptr, 0, &Phi});
      if (Phi.ExceptionalEntry && !Phi.ExceptionalEntry->isConst())
        Reads[valueKey(*Phi.ExceptionalEntry)].push_back({nullptr, 0, &Phi});
    }
    for (const MedOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (!Op.Inputs[I].isConst())
          Reads[valueKey(Op.Inputs[I])].push_back({&Op, I, nullptr});
  }

  // A bounded index into a local array may be spilled to the preceding
  // argument home. Only trust a mask written unconditionally in the entry
  // block. Neither the array, another store nor a handler can change it.
  constexpr int64_t Word = sizeof(uint32_t);
  constexpr int64_t IndexSlot = -2 * Word;
  std::map<ValueKey, const MedOp *> Defs;
  std::optional<uint64_t> IndexMask;
  const MedOp *IndexStore = nullptr;
  std::set<const MedOp *> Indexed;
  const bool Cxx = Func.ExceptionMetadata && Func.ExceptionMetadata->Cxx;
  const MedCallInfo *Throw = nullptr;
  const MedOp *ThrowSite = nullptr;
  bool OnlyLastWord = Cxx;
  if (Settled) {
    // Most candidates have no subscript. Build the definition index only
    // when the entry block actually writes the potential index slot.
    for (const auto &Op : Func.Blocks.front().Ops) {
      if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 ||
          Op.Inputs[1].Size != Word || Op.Inputs[1].isConst() ||
          FrameOffset(Op.Inputs[0]) != IndexSlot)
        continue;
      if (Defs.empty())
        for (const auto &Block : Func.Blocks)
          for (const auto &Def : Block.Ops)
            if (Def.Output.Size)
              Defs.emplace(valueKey(Def.Output), &Def);
      const auto It = Defs.find(valueKey(Op.Inputs[1]));
      if (It == Defs.end())
        continue;
      const auto &Mask = *It->second;
      if (Mask.Opcode == NdOp::INT_AND && Mask.NumInputs == 2 &&
          Mask.Inputs[1].isConst() && Mask.Inputs[1].ConstVal <= UINT32_MAX) {
        IndexMask = Mask.Inputs[1].ConstVal;
        IndexStore = &Op;
      }
    }
    if (IndexStore) {
      // An earlier reload can survive the mask store in a register.
      // Test the defining load, even when the add is in a later block.
      llvm::SmallPtrSet<const MedOp *, 8> EarlyLoads;
      for (const auto &Op : Func.Blocks.front().Ops) {
        if (&Op == IndexStore)
          break;
        if (Op.Opcode == NdOp::LOAD)
          EarlyLoads.insert(&Op);
      }
      for (const auto &Read : HandlerReads)
        if (Read.Write && Read.End > IndexSlot && Read.Begin < IndexSlot + Word)
          return Result;
      for (const auto &Block : Func.Blocks)
        for (const auto &Op : Block.Ops) {
          if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
              &Op != IndexStore) {
            const auto At = FrameOffset(Op.Inputs[0]);
            if (At && *At < IndexSlot + Word &&
                *At + Op.Inputs[1].Size > IndexSlot &&
                (&Block != &Func.Blocks.front() || &Op > IndexStore))
              return Result;
          }
          if (Op.Opcode != NdOp::INT_ADD || Op.NumInputs != 2 ||
              Op.Inputs[0].isConst() || Op.Inputs[1].isConst())
            continue;
          for (unsigned K : {0u, 1u}) {
            const auto Base = FrameOffset(Op.Inputs[K]);
            if (!Base || *Base >= IndexSlot ||
                *IndexMask >= static_cast<uint64_t>(IndexSlot - *Base))
              continue;
            auto Index = Op.Inputs[1 - K];
            auto It = Defs.find(valueKey(Index));
            if (It != Defs.end() && It->second->Opcode == NdOp::INT_MULT &&
                It->second->NumInputs == 2 && It->second->Inputs[1].isConst() &&
                It->second->Inputs[1].ConstVal == 1)
              Index = It->second->Inputs[0];
            if (Index != IndexStore->Inputs[1]) {
              It = Defs.find(valueKey(Index));
              if (It == Defs.end() || It->second->Opcode != NdOp::LOAD ||
                  It->second->NumInputs != 1 ||
                  It->second->Output.Size != Word ||
                  FrameOffset(It->second->Inputs[0]) != IndexSlot ||
                  EarlyLoads.contains(It->second))
                continue;
            }
            const auto Users = Reads.find(valueKey(Op.Output));
            if (Users != Reads.end() &&
                llvm::all_of(Users->second, [](const Read &R) {
                  return R.Op && !R.Input &&
                         ((R.Op->Opcode == NdOp::LOAD &&
                           R.Op->Output.Size == 1) ||
                          (R.Op->Opcode == NdOp::STORE &&
                           R.Op->NumInputs == 2 && R.Op->Inputs[1].Size == 1));
                })) {
              Indexed.insert(&Op);
              OnlyLastWord = true;
            }
          }
        }
    }
  }
  // In a source body the full argument list is available. Account for
  // forwarded values that have no explicit MedOp operand and for the
  // frame bytes read indirectly by a local call.
  std::map<const MedOp *, int64_t> Borrowed;
  ValueSet Passed;
  const auto Used = [&](const MedVar &V) {
    if (!V.Size)
      return false;
    llvm::SmallVector<ValueKey, 4> Work{valueKey(V)};
    ValueSet Seen;
    while (!Work.empty()) {
      const auto Key = Work.pop_back_val();
      if (!Seen.insert(Key).second)
        continue;
      if (Passed.contains(Key))
        return true;
      if (auto It = Reads.find(Key); It != Reads.end())
        for (const auto &R : It->second) {
          if (!R.Phi)
            return true;
          Work.push_back(valueKey(R.Phi->Output));
        }
    }
    return false;
  };
  if (Settled) {
    std::map<std::pair<int, int>, const MedCallInfo *> Calls;
    for (const auto &Call : Func.CallInfos) {
      if (!Calls.emplace(std::pair{Call.BlockId, Call.OpIdx}, &Call).second)
        return Result;
      for (const auto &Arg : Call.Args)
        if (!Arg.isConst())
          Passed.insert(valueKey(Arg));
    }
    size_t Listed = 0;
    for (const auto &Block : Func.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const auto &Op = Block.Ops[I];
        if (!isCall(Op))
          continue;
        const auto It = Calls.find({Block.Id, static_cast<int>(I)});
        if (It == Calls.end())
          return Result;
        const auto *Call = It->second;
        if (Op.IsTailCall ||
            (Call->IsIndirect ? (Op.Opcode != NdOp::INDIR_CALL ||
                                 !Call->ArgumentsFromPrototype)
                              : (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
                                 !Op.Inputs[0].isConst() ||
                                 Op.Inputs[0].ConstVal != Call->TargetAddr)) ||
            Call->Args.size() > Regs.size() ||
            (!Call->StackArgumentOffsets.empty() && !Call->Args.empty()))
          return Result;
        ++Listed;
        for (size_t K = 0; K < Call->Args.size(); ++K) {
          const auto &Arg = Call->Args[K];
          if (Arg.isConst())
            continue;
          const auto At = FrameOffset(Arg);
          if (!At)
            continue;
          if (Call->IsIndirect || K || *At > -Word)
            return Result;
          if (Used(Op.Output)) {
            const auto Use = Reads.find(valueKey(Op.Output));
            if (!Cxx || Passed.contains(valueKey(Op.Output)) ||
                Use == Reads.end())
              return Result;
            for (const auto &R : Use->second) {
              if (!R.Op || R.Op->Opcode != NdOp::STORE || R.Input != 1)
                return Result;
              const auto At = FrameOffset(R.Op->Inputs[0]);
              if (!At || *At + Word > IndexSlot)
                return Result;
              for (const auto &B : Func.Blocks)
                for (const auto &Load : B.Ops)
                  if (Load.Opcode == NdOp::LOAD && Load.NumInputs &&
                      FrameOffset(Load.Inputs[0]) == At)
                    return Result;
            }
          }
          const auto *Import = Image->findImportStubAt(Call->TargetAddr);
          if (Import && Import->Name == "memset" &&
              coff_loader::isX86MemoryCleanupProvider(Import->Module) &&
              Call->ArgumentsFromPrototype && Call->Args.size() == 3 &&
              Call->Args[2].isConst() && *At <= IndexSlot &&
              Call->Args[2].ConstVal <=
                  static_cast<uint64_t>(IndexSlot - *At)) {
            OnlyLastWord = true;
          } else if (Cxx && Import && Import->Name == "_CxxThrowException" &&
                     coff_loader::isX86CxxExceptionProvider(Import->Module) &&
                     Call->ArgumentsFromPrototype && *At + Word <= IndexSlot &&
                     !Throw) {
            Throw = Call;
            ThrowSite = &Op;
          } else if ((IndexStore && *At + Word > IndexSlot) ||
                     !Settled->readsOneWord(Call->TargetAddr))
            return Result;
          Borrowed.emplace(&Op, *At);
        }
      }
    if (Listed != Func.CallInfos.size())
      return Result;
    if (Cxx) {
      const auto Owner = Bodies->find(Func.Entry);
      if (!IndexStore || !Throw || Owner == Bodies->end() ||
          !Settled->cxxFrame(Func, *Owner->second, *IndexStore, *IndexMask,
                             *Throw))
        return Result;
    }
  }
  // Each register whose incoming value every read moves on or stores in
  // the frame, with the slots it goes to and the stores that save it.
  struct Saved {
    uint64_t Register = 0;
    std::vector<std::pair<int64_t, int64_t>> Slots;
    std::vector<const MedOp *> Saves;
  };
  std::vector<Saved> Stored;
  llvm::SmallVector<const MedOp *, 4> Extracts;
  for (const uint64_t Register : Regs) {
    llvm::SmallVector<MedVar, 4> Work;
    for (const MedOp &Op : Func.Blocks.front().Ops) {
      if (Op.Opcode != NdOp::COPY)
        break;
      if (!isEntryLiveInCopy(Op, Register))
        continue;
      Work.push_back(Op.Output);
      if (isRenamedEntryLiveInCopy(Op, Register))
        Work.push_back(Op.Inputs[0]);
    }
    // After binding, uses may name the formal directly instead of the
    // physical entry register, in particular in a forwarded argument.
    if (Settled)
      for (const auto &Param : Func.Params)
        if (Param.Kind == MedVar::Param && Param.RegOff == Register)
          Work.push_back(Param);
    std::vector<std::pair<int64_t, int64_t>> Slots;
    std::vector<const MedOp *> Saves;
    llvm::DenseSet<ValueKey> Seen;
    bool OnlyStored = !Work.empty();
    while (OnlyStored && !Work.empty()) {
      const MedVar Value = Work.pop_back_val();
      if (!Seen.insert(valueKey(Value)).second)
        continue;
      if (Passed.contains(valueKey(Value))) {
        OnlyStored = false;
        break;
      }
      const auto Found = Reads.find(valueKey(Value));
      if (Found == Reads.end())
        continue;
      for (const Read &R : Found->second) {
        if (R.Phi) {
          Work.push_back(R.Phi->Output);
          continue;
        }
        const MedOp &Op = *R.Op;
        if (carries(Op)) {
          if (Op.Opcode == NdOp::SUBBYTES && Op.Output.Kind == MedVar::Temp &&
              !Func.SkippedSSA)
            Extracts.push_back(&Op);
          Work.push_back(Op.Output);
          continue;
        }
        if (Op.Opcode == NdOp::STORE && R.Input == 1)
          if (const auto Offset = FrameOffset(Op.Inputs[0])) {
            Slots.emplace_back(*Offset, *Offset + Op.Inputs[1].Size);
            Saves.push_back(&Op);
            continue;
          }
        OnlyStored = false;
        break;
      }
    }
    if (OnlyStored && !Slots.empty())
      Stored.push_back({Register, std::move(Slots), std::move(Saves)});
  }
  if (Stored.empty())
    return Result;

  if (OnlyLastWord) {
    std::erase_if(Stored, [&](const Saved &S) {
      return S.Register != armreg::R1 || S.Slots.size() != 1 ||
             S.Slots[0] != std::pair{-Word, int64_t{0}};
    });
    if (Stored.empty())
      return Result;
  }
  // A frame address may address the function's own loads and stores and
  // make other frame addresses, and nothing else: one stored, passed in an
  // argument register or turned into anything else lets other code read the
  // frame, as a va_list does.  A join nothing reads takes it nowhere, as the
  // frame pointer's at an epilogue that pops the register, and neither does
  // an argument register only a call of one of the function's own handlers
  // takes, whose reads are HandlerReads, or of the runtime's local unwind,
  // which runs them: a `goto` out of a `__finally` hands them the frame.
  const auto RunsOwnHandler = [&](const MedOp &Op) {
    if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
      return false;
    const va_t Target = static_cast<va_t>(Op.Inputs[0].ConstVal);
    return OwnHandlers.count(Target) ||
           (Image && isLowSEHLocalUnwindCallee(*Image, Target));
  };
  // A fixed prototype can list the checked object pointer again as a
  // call operand. The use of R0 and the call's use of the frame address
  // describe the same one-word read. Require both explicit arguments to
  // agree with the checked throw at this exact site.
  const auto ReadsThrowObject = [&](const MedOp &Op, unsigned I) {
    return I == 1 && &Op == ThrowSite && Throw && Borrowed.count(&Op) &&
           Op.NumInputs == 3 && Op.Inputs[1].Size == Word &&
           Op.Inputs[1] == Throw->Args[0] && Op.Inputs[2] == Throw->Args[1];
  };
  const auto ToALocalUnwind = [&](const MedBlock &Block, size_t At) {
    const MedOp &Def = Block.Ops[At];
    if (const auto Found = Reads.find(valueKey(Def.Output));
        Found != Reads.end())
      for (const Read &R : Found->second)
        if (R.Phi || R.Input == 0 ||
            (!RunsOwnHandler(*R.Op) && !ReadsThrowObject(*R.Op, R.Input)))
          return false;
    for (size_t J = At + 1; J < Block.Ops.size(); ++J) {
      const MedOp &Op = Block.Ops[J];
      if (isCall(Op))
        return RunsOwnHandler(Op) ||
               (Borrowed.count(&Op) && Def.Output.RegOff == armreg::R0 &&
                FrameOffset(Def.Output) == Borrowed.at(&Op));
      if (Op.Output.Kind == MedVar::Reg &&
          Op.Output.RegOff == Def.Output.RegOff)
        return true;
    }
    return false;
  };
  // Whether an op takes \p Value, past the joins it goes through: a frame
  // pointer the unwinder restores at a handler joins the one the prologue
  // set, and those joins may only meet each other.  An argument register's
  // join a call may take without a read anyone lists.
  const auto OpReads = [&](const MedVar &Value) {
    if (InArgumentRegister(Value))
      return Reads.count(valueKey(Value)) != 0;
    llvm::SmallVector<MedVar, 4> Work{Value};
    llvm::DenseSet<ValueKey> Seen;
    while (!Work.empty()) {
      const MedVar V = Work.pop_back_val();
      if (!Seen.insert(valueKey(V)).second)
        continue;
      if (const auto Found = Reads.find(valueKey(V)); Found != Reads.end())
        for (const Read &R : Found->second) {
          if (!R.Phi)
            return true;
          Work.push_back(R.Phi->Output);
        }
    }
    return false;
  };
  const auto RestoredAtJoin = [&](const MedOp &Op) {
    if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
        Op.Output.Kind != MedVar::Reg || Op.Inputs[0].Kind != MedVar::Reg ||
        Op.Output.RegOff != Op.Inputs[0].RegOff ||
        Op.Output.Size != TRI.PointerSize || InArgumentRegister(Op.Output) ||
        (!TRI.isStackPointer(Op.Output.RegOff) &&
         !TRI.isCalleeSaveReg(Op.Output.RegOff)))
      return false;
    if (!OpReads(Op.Output))
      return true;
    // A restored SP can feed a loop PHI that independently proves the
    // same offset even when querying the copy as a new root hits a
    // cycle. Each PHI's users are checked by the normal frame walk.
    const auto Found = Reads.find(valueKey(Op.Output));
    return Found != Reads.end() &&
           llvm::all_of(Found->second, [&](const Read &R) {
             return R.Phi && R.Phi->Output.Kind == MedVar::Reg &&
                    R.Phi->Output.RegOff == Op.Output.RegOff &&
                    FrameOffset(R.Phi->Output) == FrameOffset(Op.Inputs[0]);
           });
  };
  // A private word overwritten before the entry block can even call
  // out does not escape with a later address of the same object. A
  // throw helper often reserves its exception object by pushing r3,
  // passes sp in r0 and stores the real value before calling the CRT.
  const auto ReplacedInEntry = [&](const Saved &S) {
    const auto &Entry = Func.Blocks.front();
    if (S.Saves.size() != 1 || TRI.isReturnReg(S.Register) ||
        !Entry.ExceptionalSuccs.empty() || !Entry.ExceptionalPreds.empty() ||
        !Entry.Preds.empty() || !HandlerReads.empty())
      return false;
    const auto [Begin, End] = S.Slots.front();
    if (End > 0 || Begin >= End)
      return false;
    bool Seen = false;
    for (const auto &Op : Entry.Ops) {
      if (isCall(Op) || Op.Opcode == NdOp::INTRINSIC ||
          Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::RETURN ||
          Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::BRANCH)
        return false;
      if (&Op == S.Saves.front()) {
        Seen = true;
        continue;
      }
      if (!Seen)
        continue;
      if (Op.Opcode == NdOp::LOAD)
        return false;
      if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
          Op.MemoryOrdering == NdMemoryOrdering::None &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (const auto At = FrameOffset(Op.Inputs[0]);
            At && *At <= Begin && *At + Op.Inputs[1].Size >= End)
          return true;
    }
    return false;
  };
  for (const auto &S : Stored)
    if (ReplacedInEntry(S)) {
      Dropped.insert(S.Saves.front());
      Result.insert(S.Register);
    }
  // The checked Thumb helper pair stores SP - cookie and later subtracts
  // that word from SP. Neither subtraction hands an address of a saved
  // argument to the callee. Keep checking the individual slot accesses and
  // every other use of SP, including those made by handlers.
  std::optional<seh_local_unwind::Arm32CookieSites> Cookie;
  if (Settled && Image && Bodies && TargetArch == Arch::ARM &&
      Func.ExceptionMetadata && Func.ExceptionMetadata->GSCookie)
    if (const auto Owner = Bodies->find(Func.Entry);
        Owner != Bodies->end() && Owner->second)
      Cookie = seh_local_unwind::arm32CookieSites(*Image, *Owner->second);
  const auto UsesCookieSlot = [&](const MedBlock &Block, size_t K) {
    const auto &Op = Block.Ops[K];
    if (!Cookie || (Op.Addr != Cookie->Save && Op.Addr != Cookie->Check) ||
        Op.Opcode != NdOp::INT_SUB || Op.NumInputs != 2 || Op.OriginSeq < 2 ||
        K < 2 || K + 1 >= Block.Ops.size())
      return false;
    const bool Save = Op.Addr == Cookie->Save;
    const auto Register = [](const MedVar &V, uint64_t Reg) {
      return V.Kind == MedVar::Reg && V.RegOff == Reg &&
             V.Size == sizeof(uint32_t);
    };
    const auto &SP = Op.Inputs[0];
    const auto &Global = Block.Ops[K - 1];
    const auto &Load = Save ? Global : Block.Ops[K - 2];
    const auto &Use = Block.Ops[K + 1];
    const auto Reg = Save ? armreg::R12 : armreg::R3;
    for (const auto *Step : {&Load, &Global, &Op, &Use})
      if (Step->Dead ||
          Step->MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return false;
    if (!Register(SP, armreg::SP) || FrameOffset(SP) != Cookie->Offset ||
        !Register(Op.Output, Reg) || !Register(Op.Inputs[1], Reg) ||
        Op.MemoryOrdering != NdMemoryOrdering::None || Global.Addr != Op.Addr ||
        Global.OriginSeq != Op.OriginSeq - 1 || Global.Opcode != NdOp::LOAD ||
        Global.NumInputs != 1 ||
        Global.MemoryOrdering != NdMemoryOrdering::None ||
        !Register(Global.Output, armreg::R12) || !Global.Inputs[0].isConst() ||
        Global.Inputs[0].Size != Word ||
        Global.Inputs[0].ConstVal != Cookie->Global || Load.Addr != Op.Addr ||
        Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
        !Register(Load.Output, Reg) || Load.Output != Op.Inputs[1] ||
        Use.Addr != Op.Addr || Use.OriginSeq <= 0 ||
        Use.OriginSeq - 1 != Op.OriginSeq || Use.NumInputs != 2 ||
        !Register(Use.Inputs[1], Reg) || Use.Inputs[1] != Op.Output)
      return false;
    const auto It = Reads.find(valueKey(Op.Output));
    if (It == Reads.end())
      return false;
    if (Save)
      return !Passed.contains(valueKey(Op.Output)) &&
             Use.Opcode == NdOp::STORE && Register(Use.Inputs[0], armreg::SP) &&
             Use.Inputs[0] == SP &&
             Use.MemoryOrdering == NdMemoryOrdering::Relaxed &&
             It->second.size() == 1;
    if (Load.OriginSeq != Op.OriginSeq - 2 ||
        !Register(Load.Inputs[0], armreg::SP) || Load.Inputs[0] != SP ||
        Load.MemoryOrdering != NdMemoryOrdering::Relaxed ||
        Use.Opcode != NdOp::INT_NOTEQUAL ||
        Use.MemoryOrdering != NdMemoryOrdering::None ||
        !Register(Use.Inputs[0], armreg::R12) || Use.Inputs[0] != Global.Output)
      return false;
    // Call binding may forward R3 through the mismatch block's MOV R0,R3.
    // The only possible consumer is that block's call to the verifier.
    const auto OnlyVerifier = [&](const MedVar &V) {
      if (!Passed.contains(valueKey(V)))
        return true;
      for (const auto &Call : Func.CallInfos)
        for (const auto &Arg : Call.Args) {
          if (Arg.isConst() || valueKey(Arg) != valueKey(V))
            continue;
          if (Call.IsIndirect || Call.TargetAddr != Cookie->Verifier ||
              Call.Args.size() != 1 || Arg.Size != Word || Call.BlockId < 0 ||
              size_t(Call.BlockId) >= Func.Blocks.size())
            return false;
          const auto &Site = Func.Blocks[Call.BlockId];
          if (Site.Id != Call.BlockId || Call.OpIdx < 0 ||
              size_t(Call.OpIdx) >= Site.Ops.size() ||
              Site.Ops[Call.OpIdx].Addr != Cookie->Mismatch)
            return false;
        }
      return true;
    };
    return OnlyVerifier(Op.Output) &&
           llvm::all_of(It->second, [&](const Read &R) {
             if (R.Phi)
               return !Used(R.Phi->Output);
             return (R.Op == &Use && R.Input == 1) ||
                    (R.Op && R.Op->Addr == Cookie->Mismatch && R.Input == 0 &&
                     R.Op->Opcode == NdOp::COPY && R.Op->NumInputs == 1 &&
                     Register(R.Op->Inputs[0], Reg) &&
                     Register(R.Op->Output, armreg::R0) &&
                     OnlyVerifier(R.Op->Output) &&
                     !Reads.count(valueKey(R.Op->Output)));
           });
  };
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args)
        if (FrameOffset(Arg) &&
            (!FrameOffset(Phi.Output) || InArgumentRegister(Phi.Output)) &&
            OpReads(Phi.Output))
          return Result;
    for (size_t K = 0; K < Block.Ops.size(); ++K) {
      const MedOp &Op = Block.Ops[K];
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        if (!FrameOffset(Op.Inputs[I]))
          continue;
        if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) && I == 0)
          continue;
        if (ReadsThrowObject(Op, I))
          continue;
        if (I == 0 && UsesCookieSlot(Block, K))
          continue;
        // SSA names the unwinder's restored frame registers with
        // copies at handler entry. A copy with no observer, including
        // through its PHIs, does not expose an address.
        if (RestoredAtJoin(Op) ||
            (Indexed.count(&Op) && !Passed.contains(valueKey(Op.Output))))
          continue;
        // Thumb ADDS updates NZCV while adjusting the frame pointer.
        // An unread flag carries no address out of the frame. Check
        // every use of the pointer itself as usual.
        if (Op.Output.Kind == MedVar::Flag &&
            (Op.Opcode == NdOp::INT_SLESS || Op.Opcode == NdOp::INT_EQUAL ||
             Op.Opcode == NdOp::INT_CARRY || Op.Opcode == NdOp::INT_SOVF) &&
            !Reads.contains(valueKey(Op.Output)))
          continue;
        // The address for an indexed byte access is often formed in
        // an argument register. Account for all uses, including calls.
        if (Settled && InArgumentRegister(Op.Output) &&
            !Passed.contains(valueKey(Op.Output)) &&
            (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::COPY) &&
            FrameOffset(Op.Output))
          if (auto It = Reads.find(valueKey(Op.Output));
              It != Reads.end() && llvm::all_of(It->second, [&](const Read &R) {
                return R.Op && Indexed.count(R.Op);
              }))
            continue;
        if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ADD ||
             Op.Opcode == NdOp::INT_SUB) &&
            FrameOffset(Op.Output) &&
            (!InArgumentRegister(Op.Output) || ToALocalUnwind(Block, K)))
          continue;
        return Result;
      }
    }
  }

  // Whether something takes a byte of \p Value other than the moves that
  // carry it on, as the copy of a `pop`'s load into its register: a register
  // a return hands back is taken, which no return lists yet.
  const auto Taken = [&](const MedVar &Value) {
    llvm::SmallVector<MedVar, 4> Work{Value};
    llvm::DenseSet<ValueKey> Seen;
    while (!Work.empty()) {
      const MedVar V = Work.pop_back_val();
      if (!Seen.insert(valueKey(V)).second)
        continue;
      if (Passed.contains(valueKey(V)) ||
          (V.Kind == MedVar::Reg && TRI.isReturnReg(V.RegOff) &&
           (!Settled || V.RegOff != armreg::R1)))
        return true;
      const auto Found = Reads.find(valueKey(V));
      if (Found == Reads.end())
        continue;
      for (const Read &R : Found->second) {
        if (R.Phi) {
          Work.push_back(R.Phi->Output);
          continue;
        }
        if (!carries(*R.Op))
          return true;
        Work.push_back(R.Op->Output);
      }
    }
    return false;
  };

  llvm::DenseMap<int, size_t> IndexOf;
  for (size_t B = 0; B < Func.Blocks.size(); ++B)
    IndexOf[Func.Blocks[B].Id] = B;
  size_t WorkRemaining = limits::ir::kSourceEntrySpillWork;
  // An alignment pop can precede a branch into a shared continuation
  // instead of a return. Only discard a restore whose sole destination
  // is the scratch register and whose physical register is replaced
  // again before any call could take it, including as an implicit input.
  const auto ReplacedScratch = [&](const MedBlock &Block, size_t At) {
    const auto &Load = Block.Ops[At];
    const auto &Branch = Block.Ops.back();
    if (TargetArch != Arch::ARM || Format != BinaryFormat::ELF ||
        Func.SkippedSSA || Load.Output.Size != Word ||
        Load.Output.Kind != MedVar::Temp ||
        Block.Role != MedBlockRole::Machine || Block.isRuntimeEntry() ||
        Block.Succs.size() != 1 || !Block.ExceptionalSuccs.empty() ||
        Branch.Opcode != NdOp::BRANCH || Branch.NumInputs != 1 ||
        !Branch.Inputs[0].isConst())
      return false;
    const auto It = Reads.find(valueKey(Load.Output));
    if (It == Reads.end() || It->second.size() != 1)
      return false;
    const auto *Copy = It->second.front().Op;
    if (!Copy || Copy->Opcode != NdOp::COPY || Copy->Addr != Load.Addr ||
        Copy->NumInputs != 1 || Copy->Inputs[0] != Load.Output ||
        Copy->Output.Kind != MedVar::Reg || Copy->Output.RegOff != armreg::R3 ||
        Copy->Output.Size != Word || Reads.count(valueKey(Copy->Output)))
      return false;
    const auto To = IndexOf.find(Block.Succs.front());
    if (To == IndexOf.end())
      return false;
    const auto &Next = Func.Blocks[To->second];
    if (Next.StartAddr != Branch.Inputs[0].ConstVal || Next.isRuntimeEntry() ||
        Next.Role != MedBlockRole::Machine || !Next.ExceptionalSuccs.empty())
      return false;
    bool Restored = false;
    for (const auto &Op : llvm::ArrayRef(Block.Ops).drop_front(At + 1)) {
      if (!WorkRemaining || isCall(Op))
        return false;
      --WorkRemaining;
      if (Op.Output.Kind == MedVar::Reg &&
          Op.Output.RegOff == TRI.StackPointer) {
        if (Op.Addr != Load.Addr || FrameOffset(Op.Output) != 0)
          return false;
        Restored = true;
      }
    }
    if (!Restored)
      return false;
    for (const auto &Op : Next.Ops) {
      if (!WorkRemaining || isCall(Op))
        return false;
      --WorkRemaining;
      if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == armreg::R3)
        return Op.Opcode == NdOp::COPY && Op.Output.Size == Word &&
               Op.NumInputs == 1 && Op.Inputs[0].Size == Word &&
               Op.Inputs[0].Kind != MedVar::Unspecified &&
               !isEntryLiveInCopy(Op, armreg::R3);
    }
    return false;
  };

  // The frame's loads.  One reads nothing where nothing takes its value and
  // its block returns with no call after it, which could take the register
  // it went to as an argument.
  struct FrameLoad {
    int64_t Begin = 0;
    int64_t End = 0;
    bool Unread = false;
  };
  llvm::DenseMap<const MedOp *, size_t> LoadIndex;
  std::vector<FrameLoad> Loads;
  const auto Layout = TRI.integerArgumentLayout(Format);
  for (const MedBlock &Block : Func.Blocks) {
    const MedVar *SP = nullptr;
    const MedOp *Address = nullptr;
    std::optional<int64_t> Outgoing;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (Op.Output.Kind == MedVar::Reg &&
          Op.Output.RegOff == TRI.StackPointer) {
        SP = &Op.Output;
        Outgoing.reset();
        Address = nullptr;
      }
      // A caller can forward an incoming argument to [sp] after branching
      // away from the prologue. The lift snapshots sp for that store. When
      // the call has no stack summary yet, its first stack word may still
      // read the store, even if this block never wrote sp.
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0].Kind == MedVar::Reg &&
          TRI.isStackPointer(Op.Inputs[0].RegOff))
        Address = &Op;
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 && Address &&
          Address->Addr == Op.Addr && Address->Output == Op.Inputs[0])
        Outgoing = FrameOffset(Op.Inputs[0]);
      if (isCall(Op) && Outgoing && Op.CalleeStackArgs < 0 &&
          !Op.IntegerCallSignature && !Op.ScalarCallSignature &&
          !RunsOwnHandler(Op)) {
        LoadIndex[&Op] = Loads.size();
        Loads.push_back({*Outgoing, *Outgoing + Layout.SlotBytes, false});
      }
      // A fixed call reads its outgoing stack slots before call recovery
      // has attached the operands. Storing r2/r3 there can forward both
      // words to fma, even when the caller never loads the slots itself.
      if (isCall(Op) && !Op.IntegerCallSignature && !Op.ScalarCallSignature &&
          Op.CalleeStackArgs > static_cast<int>(Layout.Registers.size())) {
        const auto Offset = SP ? FrameOffset(*SP) : std::nullopt;
        if (!Offset || *Offset > 0)
          return Result;
        const int64_t Begin = *Offset + Layout.CallStackBase;
        const int64_t Count =
            Op.CalleeStackArgs - static_cast<int>(Layout.Registers.size());
        LoadIndex[&Op] = Loads.size();
        Loads.push_back({Begin, Begin + Count * Layout.SlotBytes, false});
      }
      if (const auto It = Borrowed.find(&Op); It != Borrowed.end()) {
        if (LoadIndex.count(&Op))
          return Result;
        LoadIndex[&Op] = Loads.size();
        Loads.push_back({It->second, It->second + TRI.PointerSize, false});
      }
      if (Op.Opcode != NdOp::LOAD || Op.NumInputs < 1)
        continue;
      const auto Offset = FrameOffset(Op.Inputs[0]);
      if (!Offset)
        continue;
      const bool Unread =
          !Taken(Op.Output) &&
          ((Block.Ops.back().Opcode == NdOp::RETURN &&
            std::none_of(Block.Ops.begin() + static_cast<std::ptrdiff_t>(I) + 1,
                         Block.Ops.end(), isCall)) ||
           ReplacedScratch(Block, I));
      LoadIndex[&Op] = Loads.size();
      Loads.push_back({*Offset, *Offset + Op.Output.Size, Unread});
    }
  }

  // Whether a return may hand back \p Register as the function was entered
  // with it: some way from the entry to a return writes no byte of it, nor
  // calls, as a destructor that returns `this` leaves r0.  That is the
  // return's value until the return contracts settle it, which no return
  // lists yet.
  const auto MayReturnIncoming = [&](uint64_t Register) {
    const auto Writes = [&](const MedBlock &Block) {
      return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
        if (isCall(Op))
          return true;
        const MedVar &Out = Op.Output;
        return Out.Kind == MedVar::Reg && Out.Size &&
               Out.RegOff < Register + TRI.FullRegWidth &&
               Register < Out.RegOff + Out.Size &&
               !isEntryLiveInCopy(Op, Out.RegOff);
      });
    };
    std::vector<char> Untouched(Func.Blocks.size(), 0);
    llvm::SmallVector<size_t, 8> Work{0};
    Untouched[0] = 1;
    while (!Work.empty()) {
      const MedBlock &Block = Func.Blocks[Work.pop_back_val()];
      if (Writes(Block))
        continue;
      if (!Block.Ops.empty() && Block.Ops.back().Opcode == NdOp::RETURN)
        return true;
      for (const int Succ : Block.Succs)
        if (const auto Found = IndexOf.find(Succ);
            Found != IndexOf.end() && !Untouched[Found->second]) {
          Untouched[Found->second] = 1;
          Work.push_back(Found->second);
        }
    }
    return false;
  };

  // Whether every load that takes a byte of [Begin, End) reads bytes other
  // stores overwrote on every way to it from \p Save in the entry block, as
  // a slot MSVC reserves with `push {r2, r3, ...}` is a local the function
  // writes before it reads.  A handler the unwinder enters knows what each
  // block it guards had written when it began, as the exception may strike
  // before any of its stores; a block no edge reaches knows of no write.
  const auto OverwrittenBeforeRead = [&](const MedOp *Save, int64_t Begin,
                                         int64_t End) {
    const int64_t Width = End - Begin;
    if (Width <= 0 || Width > 32)
      return false;
    const uint32_t All =
        Width == 32 ? ~uint32_t{0} : (uint32_t{1} << Width) - 1;
    const auto BytesOf = [&](int64_t Lo, int64_t Hi) -> uint32_t {
      Lo = std::max(Lo, Begin);
      Hi = std::min(Hi, End);
      if (Lo >= Hi)
        return 0;
      const int64_t N = Hi - Lo;
      return (N == 32 ? ~uint32_t{0} : (uint32_t{1} << N) - 1) << (Lo - Begin);
    };
    const MedBlock &Entry = Func.Blocks.front();
    const auto SaveAt =
        std::find_if(Entry.Ops.begin(), Entry.Ops.end(),
                     [&](const MedOp &Op) { return &Op == Save; });
    if (SaveAt == Entry.Ops.end())
      return false;
    const size_t First = static_cast<size_t>(SaveAt - Entry.Ops.begin()) + 1;
    // What each block's ops write of the bytes, and whether a taken load
    // reads one before it is written, from what the block enters with, or a
    // handler run out of line may read one where an op of its range runs.
    const auto Walk = [&](size_t B, uint32_t Mask,
                          bool Check) -> std::optional<uint32_t> {
      const MedBlock &Block = Func.Blocks[B];
      if (Block.Ops.size() >= WorkRemaining)
        return std::nullopt;
      WorkRemaining -= Block.Ops.size() + 1;
      for (size_t I = B == 0 ? First : 0; I < Block.Ops.size(); ++I) {
        const MedOp &Op = Block.Ops[I];
        if (Check)
          for (const HandlerRead &Read : HandlerReads) {
            if (Read.Write)
              continue;
            const uint32_t Bytes = BytesOf(Read.Begin, Read.End);
            if ((Mask & Bytes) != Bytes && Read.Range.contains(Op.Addr))
              return std::nullopt;
          }
        if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2)
          if (const auto Offset = FrameOffset(Op.Inputs[0]))
            Mask |= BytesOf(*Offset, *Offset + Op.Inputs[1].Size);
        if (Check && (Op.Opcode == NdOp::LOAD || isCall(Op)))
          if (const auto Found = LoadIndex.find(&Op);
              Found != LoadIndex.end()) {
            const FrameLoad &Load = Loads[Found->second];
            const uint32_t Read = BytesOf(Load.Begin, Load.End);
            if (!Load.Unread && (Mask & Read) != Read)
              return std::nullopt;
          }
      }
      return Mask;
    };
    std::vector<uint32_t> In(Func.Blocks.size(), All);
    std::vector<char> Reached(Func.Blocks.size(), 0);
    llvm::SmallVector<size_t, 8> Work;
    Reached[0] = 1;
    In[0] = 0;
    Work.push_back(0);
    for (size_t B = 1; B < Func.Blocks.size(); ++B)
      if (Func.Blocks[B].Preds.empty() &&
          Func.Blocks[B].ExceptionalPreds.empty()) {
        Reached[B] = 1;
        In[B] = 0;
        Work.push_back(B);
      }
    const auto Meet = [&](int Id, uint32_t Mask) {
      const auto Found = IndexOf.find(Id);
      if (Found == IndexOf.end())
        return;
      const size_t S = Found->second;
      const uint32_t Next = Reached[S] ? (In[S] & Mask) : Mask;
      if (Reached[S] && Next == In[S])
        return;
      Reached[S] = 1;
      In[S] = Next;
      Work.push_back(S);
    };
    while (!Work.empty()) {
      const size_t B = Work.pop_back_val();
      const auto Mask = Walk(B, In[B], /*Check=*/false);
      if (!Mask)
        return false;
      const uint32_t Out = *Mask;
      for (const int Succ : Func.Blocks[B].Succs)
        Meet(Succ, Out);
      for (const ExceptionalEdge &Edge : Func.Blocks[B].ExceptionalSuccs)
        Meet(Edge.BlockId, In[B]);
    }
    for (size_t B = 0; B < Func.Blocks.size(); ++B)
      if (Reached[B] && !Walk(B, In[B], /*Check=*/true))
        return false;
    return true;
  };

  // A register is only saved where no load that reads anything takes a byte
  // of its slots, or every save in the entry block is overwritten
  // before the first corresponding read. An overlap between two saves
  // is safe only if the later save passes its own proof as well.
  for (const Saved &S : Stored) {
    if (Result.count(S.Register) ||
        (S.Register == TRI.IntReturnReg && MayReturnIncoming(S.Register)))
      continue;
    // A handler run out of line reads a slot of its own.
    const bool HandlerReadsIt =
        llvm::any_of(S.Slots, [&](const std::pair<int64_t, int64_t> &Slot) {
          return llvm::any_of(HandlerReads, [&](const HandlerRead &Read) {
            return !Read.Write && Read.Begin < Slot.second &&
                   Slot.first < Read.End;
          });
        });
    const bool Unread = llvm::all_of(Loads, [&](const FrameLoad &Load) {
      return Load.Unread ||
             llvm::none_of(
                 S.Slots, [&](const std::pair<int64_t, int64_t> &Slot) {
                   return Load.Begin < Slot.second && Slot.first < Load.End;
                 });
    });
    const auto Unobserved = [&] {
      for (size_t I = 0; I < S.Saves.size(); ++I) {
        const auto [Begin, End] = S.Slots[I];
        if (!OverwrittenBeforeRead(S.Saves[I], Begin, End))
          return false;
      }
      return true;
    };
    if ((Unread && !HandlerReadsIt) || Unobserved()) {
      Result.insert(S.Register);
      Dropped.insert(S.Saves.begin(), S.Saves.end());
    }
  }
  if (Dropped.empty())
    return Result;
  // STRB and STRH first extract the bytes they store. Leaving the
  // extraction behind would report a read of the incoming register even
  // when its only users are the stores we just proved unobservable.
  for (const MedOp *Op : Extracts) {
    const auto Found = Reads.find(valueKey(Op->Output));
    if (Found != Reads.end() && llvm::all_of(Found->second, [&](const Read &R) {
          return R.Op && R.Input == 1 && R.Op->Opcode == NdOp::STORE &&
                 Dropped.contains(R.Op);
        }))
      Dropped.insert(Op);
  }
  // A renamed live-in and its original value can have separate users.
  // Check both against the same index before erasing any instructions.
  for (const MedOp &Op : Func.Blocks.front().Ops) {
    if (!isEntryLiveInCopy(Op, Op.Output.RegOff) ||
        !Result.count(Op.Output.RegOff))
      continue;
    const auto StillRead = [&](const MedVar &V) {
      const auto Found = Reads.find(valueKey(V));
      return Found != Reads.end() &&
             llvm::any_of(Found->second, [&](const Read &R) {
               return R.Phi || (R.Op != &Op && !Dropped.contains(R.Op));
             });
    };
    if (!StillRead(Op.Output) && !StillRead(Op.Inputs[0]))
      Dropped.insert(&Op);
  }
  return Result;
}

/// MSVC can repeat the protected range of a nested finally in the parent,
/// immediately before the row that calls its owner. Only the child runs
/// that range. Keep the original binary table intact and project the copy
/// in source MedIR only when that child has the identical row itself.
void projectNestedARMFinallyScopes(
    const BinaryImage &Image, MedFunc &Parent,
    const std::map<va_t, const ExceptionFunction *> &Bodies,
    const std::map<va_t, va_t> &Owners) {
  if (!Parent.ExceptionMetadata || !Parent.ExceptionMetadata->SEH)
    return;
  auto &EH = *Parent.ExceptionMetadata;
  auto &Rows = EH.SEH->Scopes;
  if (EH.Encoding != ExceptionEncoding::ARM32Unpacked ||
      EH.ParseStatus != ExceptionParseStatus::Complete ||
      EH.CodeRange.Begin != Parent.Entry || !EH.FragmentRanges.empty() ||
      Rows.size() < 2 || Rows.size() > std::numeric_limits<uint32_t>::max() ||
      llvm::all_of(Rows,
                   [&](const SEHScopeRecord &R) {
                     return EH.CodeRange.contains(R.GuardedRange);
                   }) ||
      Image.functionHasBytePatch(Parent.Entry))
    return;

  const auto IsFinally = [](const SEHScopeRecord &R) {
    return R.Kind == SEHScopeKind::Finally &&
           R.ParseStatus == ExceptionParseStatus::Complete &&
           R.FilterOrFinallyVA && R.HandlerVA == R.FilterOrFinallyVA &&
           !R.ContinuationVA && !R.NormalizedFilterVA;
  };
  constexpr uint32_t Foreign = std::numeric_limits<uint32_t>::max();
  std::vector<uint32_t> Index(Rows.size(), Foreign);
  uint32_t Next = 0;
  for (size_t I = 0; I < Rows.size(); ++I) {
    const auto &Row = Rows[I];
    if (EH.CodeRange.contains(Row.GuardedRange)) {
      Index[I] = Next++;
      continue;
    }
    if (I + 1 == Rows.size() || !IsFinally(Row))
      return;
    const auto &Outer = Rows[I + 1];
    if (!IsFinally(Outer) || !EH.CodeRange.contains(Outer.GuardedRange))
      return;
    const auto Owner = Owners.find(Outer.HandlerVA);
    const auto Body = Bodies.find(Outer.HandlerVA);
    if (Owner == Owners.end() || Owner->second != Parent.Entry ||
        Body == Bodies.end() || !Body->second ||
        Image.functionHasBytePatch(Outer.HandlerVA))
      return;
    const auto &Child = *Body->second;
    if (Child.Encoding != ExceptionEncoding::ARM32Unpacked ||
        Child.ParseStatus != ExceptionParseStatus::Complete ||
        Child.CodeRange.Begin != Outer.HandlerVA ||
        EH.CodeRange.overlaps(Child.CodeRange) ||
        !Child.CodeRange.contains(Row.GuardedRange) ||
        Child.ownsCode(Row.HandlerVA) || EH.ownsCode(Row.HandlerVA) ||
        !Child.SEH || Child.SEH->Scopes.size() != 1)
      return;
    const auto &Owned = Child.SEH->Scopes.front();
    if (!IsFinally(Owned) || Owned.HandlerVA != Row.HandlerVA ||
        Owned.GuardedRange.Begin != Row.GuardedRange.Begin ||
        Owned.GuardedRange.End != Row.GuardedRange.End)
      return;
  }

  // The local unwind protocol names rows by index. Validate every use
  // before changing either the table or the exits.
  for (const auto &Exit : Parent.SEHLocalUnwindExits)
    for (const auto &Handler : Exit.Handlers)
      if (Handler.ScopeIndex >= Rows.size() ||
          Index[Handler.ScopeIndex] == Foreign ||
          Rows[Handler.ScopeIndex].HandlerVA != Handler.Entry)
        return;
  for (auto &Exit : Parent.SEHLocalUnwindExits)
    for (auto &Handler : Exit.Handlers)
      Handler.ScopeIndex = Index[Handler.ScopeIndex];
  std::erase_if(Rows, [&](const SEHScopeRecord &Row) {
    return !EH.CodeRange.contains(Row.GuardedRange);
  });
}

struct ARMHandlerOwner {
  va_t Entry;
  SEHScopeKind Kind;
};

struct ARMUnwindCall {
  MedCallInfo *Call;
  MedOp *Op;
  MedVar Pointer;
};
using ARMUnwindCalls = std::map<va_t, llvm::SmallVector<ARMUnwindCall, 2>>;

/// A synthetic local-unwind call is the one exception to the ordinary
/// call signature rule. Its callee can take a saved register in place of
/// the frame only if the same entry-stack address is proved throughout
/// the protected range and available in the parent's entry block.
void collectARMHandlerCalls(const BinaryImage &Image, MedFunc &F,
                            const std::map<va_t, ARMHandlerOwner> &Owners,
                            std::set<va_t> &Standalone,
                            std::map<va_t, uint64_t> &Nested,
                            ARMUnwindCalls &Unwinds) {
  std::set<std::pair<va_t, va_t>> Dispatch;
  if (Image.Arch == Arch::AArch64 && !F.SEHLocalUnwindExits.empty() &&
      !Nested.empty() && F.CompleteLiftCoverage && !F.SkippedSSA &&
      !F.Blocks.empty() && F.Blocks.front().StartAddr == F.Entry &&
      F.Blocks.front().Preds.empty() &&
      F.UnsafeIndirectBranchAddresses.empty() &&
      !Image.functionHasBytePatch(F.Entry))
    for (const auto &Exit : F.SEHLocalUnwindExits)
      for (const auto &H : Exit.Handlers)
        if (Nested.contains(H.Entry))
          Dispatch.emplace(Exit.CallAddr, H.Entry);

  std::optional<MedEntryStackOffsets> Stack;
  llvm::DenseMap<std::pair<int, int>, MedCallInfo *> Calls;
  auto Record = [&](MedBlock &Block, MedOp &Op, va_t Target, uint64_t Reg) {
    if (!Dispatch.count({Op.Addr, Target}) || Op.OriginSeq != -1 || Op.Dead ||
        Op.IsTailCall || Op.SourceCallHint || Op.IntegerCallSignature ||
        Op.ScalarCallSignature || (Op.NumInputs != 1 && Op.NumInputs != 3) ||
        &Block == &F.Blocks.front())
      return false;
    const auto Owner = Owners.find(Target);
    const auto Inherited = F.SEHFuncletRegisters.find(Target);
    if (Owner == Owners.end() || Owner->second.Entry != F.Entry ||
        Owner->second.Kind != SEHScopeKind::Finally ||
        Inherited == F.SEHFuncletRegisters.end())
      return false;
    const auto Value = Inherited->second.find(Reg);
    if (Value == Inherited->second.end() ||
        Value->second.ValueKind !=
            SEHFuncletRegisterValue::Kind::EntryStackOffset)
      return false;

    if (!Stack) {
      Stack.emplace(F, Image.Arch, Image.abiFormat());
      for (auto &CI : F.CallInfos) {
        auto [It, New] = Calls.try_emplace({CI.BlockId, CI.OpIdx}, &CI);
        if (!New)
          It->second = nullptr;
      }
    }
    auto *Call =
        Calls.lookup({Block.Id, static_cast<int>(&Op - Block.Ops.data())});
    if (!Call || Call->TargetAddr != Target || Call->IsIndirect ||
        Call->SourceCallHint || Call->ArgumentsFromPrototype ||
        Call->IndirectResultArgument || Call->Args.size() + 1 != Op.NumInputs)
      return false;
    const auto &TRI = getTargetRegInfo(Image.Arch);
    for (const auto &Def : F.Blocks.front().Ops) {
      const auto &V = Def.Output;
      if (Def.Dead || V.Kind != MedVar::Reg || V.Size != TRI.PointerSize ||
          V.RegOff != Reg || Stack->query(V) != Value->second.Offset)
        continue;
      if (!Call->Args.empty()) {
        // Call recovery can rebuild the argument list from the ABI
        // without changing the already bound operands on the operation.
        const auto &Flag = Call->Args[0];
        const auto &Frame = Call->Args[1];
        const bool Recovered =
            Flag.Kind == MedVar::Reg && Flag.RegOff == a64reg::X0 &&
            Frame.Kind == MedVar::Reg && Frame.RegOff == TRI.FramePointer;
        if (!Op.Inputs[1].isConst() || Op.Inputs[1].ConstVal != 1 ||
            Op.Inputs[2] != V || Flag.Size != V.Size || Frame.Size != V.Size ||
            (!Recovered && (Flag != Op.Inputs[1] || Frame != V)))
          return false;
      }
      Unwinds[Target].push_back({Call, &Op, V});
      return true;
    }
    return false;
  };
  for (auto &Block : F.Blocks)
    for (auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst()) {
        const auto Target = Op.Inputs[0].ConstVal;
        Standalone.erase(Target);
        auto Child = Nested.find(Target);
        if (Child != Nested.end() && !Record(Block, Op, Target, Child->second))
          Nested.erase(Child);
      }
}

void bindARMUnwindCalls(const ARMUnwindCalls &Unwinds, va_t Entry) {
  const auto Sites = Unwinds.find(Entry);
  if (Sites == Unwinds.end())
    return;
  for (const auto &[Call, Op, Pointer] : Sites->second) {
    // The certified local unwind always requests abnormal termination.
    Call->Args = {
        MedVar::makeConst(1, Pointer.Size, ConstantAddressProvenance::Scalar),
        Pointer};
    Op->NumInputs = 1;
    for (const auto &Arg : Call->Args)
      Op->addInput(Arg);
  }
}

} // namespace

std::set<uint64_t> dropOnlySavedArgumentRegisters(
    MedFunc &Func, Arch TargetArch, BinaryFormat Format,
    llvm::ArrayRef<uint64_t> Regs, const BinaryImage *Image,
    const std::map<va_t, const LowFunc *> *Bodies) {
  llvm::DenseSet<const MedOp *> Dropped;
  std::set<uint64_t> Registers =
      onlySaved(Func, TargetArch, Format, Regs, Image, Bodies, Dropped);
  if (Dropped.empty())
    return Registers;
  // What the saves store is no value the function or anything after it
  // sees: neither C route writes it.
  for (MedBlock &Block : Func.Blocks)
    llvm::erase_if(Block.Ops,
                   [&](const MedOp &Op) { return Dropped.contains(&Op); });
  return Registers;
}

namespace {
/// An empty CRT callback table passes X0 straight back. The preceding
/// call need not return a value. Keep both calls and their exception edges,
/// and check that the caller overwrites X0 before any possible use.
bool emptyArm64TableCall(const BinaryImage &Image, const MedOp &Op) {
  const va_t Site = Op.Addr;
  // STR WZR through a nonvolatile register, MOV W0 from another, BL.
  auto PC = Image.readVA(Site, 16);
  if (!PC || !Image.hasExecutableCodeOwnerRange(Site, 16) || Site % 4)
    return false;
  auto After = [&](unsigned I) { return readLE<uint32_t>(PC + 4 * I); };
  if (!((After(1) == 0xb900d27f && After(2) == 0x2a1403e0) ||
        (After(1) == 0xb90062bf && After(2) == 0x2a1303e0)) ||
      (After(3) >> 26) != 0x25 || (After(0) >> 26) != 0x25)
    return false;
  const va_t Entry = Op.Inputs[0].ConstVal;
  if (Entry != Site + llvm::SignExtend64<28>((After(0) & 0x03ffffffu) << 2) ||
      Entry % 4 || !Image.hasExecutableCodeOwnerRange(Entry, 100))
    return false;
  const auto *B = Image.readVA(Entry, 100);
  if (!B)
    return false;
  auto W = [&](unsigned I) { return readLE<uint32_t>(B + 4 * I); };
  // ADRP and unshifted ADD form both bounds. Resolve each relative
  // to its own page, and require equality after the sentinel word.
  auto Address = [&](unsigned Pos, unsigned PageReg,
                     unsigned Dest) -> std::optional<va_t> {
    auto Adrp = W(Pos), Add = W(Pos + 1);
    if ((Adrp & 0x9f00001fu) != (0x90000000u | PageReg) ||
        (Add & 0xffc003ffu) != (0x91000000u | PageReg << 5 | Dest))
      return std::nullopt;
    int64_t Pages = llvm::SignExtend64<21>((((Adrp >> 5) & 0x7ffff) << 2) |
                                           ((Adrp >> 29) & 3));
    return ((Entry + 4 * Pos) & ~va_t(4095)) + Pages * 4096 +
           ((Add >> 10) & 4095);
  };
  auto Empty = [&](unsigned Pos, unsigned R1, unsigned R2, unsigned R3) {
    auto Base = Address(Pos, 8, R1), End = Address(Pos + 2, R2, R3);
    return Base && End && *Base + 8 == *End;
  };
  // The comparison is after the saves. B.HS goes directly to the
  // inverse restores, bypassing all loads and calls in the loop.
  if (W(0) == 0xd503237f && W(1) == 0xa9bf53f3 && W(2) == 0xa9bf7bfd &&
      W(3) == 0x910003fd)
    return Empty(4, 9, 8, 20) && W(8) == 0x91002128 && W(9) == 0x91002133 &&
           W(10) == 0xeb14011f && W(11) == 0x54000142 && W(21) == 0xa8c17bfd &&
           W(22) == 0xa8c153f3 && W(23) == 0xd50323ff && W(24) == 0xd65f03c0;
  if (W(0) == 0xa9be53f3 && W(1) == 0xa9015bf5 && W(2) == 0xa9bf7bfd &&
      W(3) == 0x910003fd)
    return Empty(4, 8, 9, 21) && W(8) == 0x91002113 && W(9) == 0x91002108 &&
           W(10) == 0xeb15011f && W(11) == 0x54000142 && W(21) == 0xa8c17bfd &&
           W(22) == 0xa9415bf5 && W(23) == 0xa8c253f3 && W(24) == 0xd65f03c0;
  // With shrink wrapping the taken edge precedes even the saves.
  auto Ret = Image.readVA(Entry + 100, 4);
  return Empty(0, 9, 8, 1) && W(4) == 0x91002128 && W(5) == 0xeb01011f &&
         W(6) == 0x54000262 && Ret &&
         Image.hasExecutableCodeOwnerRange(Entry + 100, 4) &&
         readLE<uint32_t>(Ret) == 0xd65f03c0;
}

void settleArm64EmptyTableInputs(
    const BinaryImage &Image, std::vector<MedFunc> &Funcs,
    const std::map<va_t, const MedFunc *> &Callees) {
  if (Image.Format != BinaryFormat::COFF || Image.IsRelocatable ||
      Image.Bits != Bitness::Bits64 || !Image.BytePatchRanges.empty())
    return;
  for (auto &F : Funcs) {
    if (!F.CompleteLiftCoverage || F.SkippedSSA || F.AnalysisOnly ||
        F.AnalystStackFrame || !F.UnsafeIndirectBranchAddresses.empty())
      continue;
    for (auto &Call : F.CallInfos) {
      if (Call.IsIndirect || Call.SourceCallHint ||
          Call.ArgumentsFromPrototype || Call.ArgumentsInCalleeRegisterOrder ||
          Call.FloatingRegisterArgCount > 0 ||
          Call.IntegerRegisterArgCount != 1 || Call.Args.size() != 1 ||
          Call.Args.front().Kind != MedVar::Reg ||
          Call.Args.front().Size != 8 || !Call.StackArgumentOffsets.empty() ||
          Call.BlockId < 0 || Call.OpIdx <= 0 ||
          size_t(Call.BlockId) >= F.Blocks.size())
        continue;
      const auto &Block = F.Blocks[Call.BlockId];
      if (Block.Id != Call.BlockId || size_t(Call.OpIdx) >= Block.Ops.size())
        continue;
      const auto &Op = Block.Ops[Call.OpIdx];
      const auto &Prev = Block.Ops[Call.OpIdx - 1];
      if (Prev.Opcode != NdOp::CALL || Prev.Addr + 4 != Op.Addr ||
          Op.Opcode != NdOp::CALL || Op.NumInputs != 1 ||
          !Op.Inputs[0].isConst() || Op.IsTailCall || Op.SourceCallHint ||
          Op.Inputs[0].ConstVal != Call.TargetAddr ||
          !emptyArm64TableCall(Image, Op))
        continue;
      if (const auto It = Callees.find(Call.TargetAddr); It != Callees.end()) {
        const auto &C = *It->second;
        if (!C.CompleteLiftCoverage || C.SkippedSSA || C.AnalysisOnly ||
            C.IsVariadic || C.HasUnresolvedSEHFrame || C.Params.size() != 1 ||
            C.SourceTypeHint || C.SourceParametersBound ||
            C.AnalystStackFrame || !C.MultiReturn.empty() ||
            !C.UnsafeIndirectBranchAddresses.empty())
          continue;
      }
      // Only the source-level argument is unobserved. Preserve the original
      // callee's input and return contract for every other user.
      Call.Args.front() =
          MedVar::makeConst(0, 8, ConstantAddressProvenance::Scalar);
    }
  }
}
} // namespace

void settleARMSourceSpills(const BinaryImage &Image,
                           std::vector<MedFunc> &Funcs,
                           const std::map<va_t, const MedFunc *> &Callees,
                           llvm::ArrayRef<LowFunc> Originals) {
  if (Image.Arch == Arch::AArch64) {
    settleArm64EmptyTableInputs(Image, Funcs, Callees);
    return;
  }
  if (Image.Arch != Arch::ARM || Image.abiFormat() != BinaryFormat::COFF)
    return;
  const auto Regs =
      getTargetRegInfo(Image.Arch).integerParamRegs(Image.abiFormat());
  std::map<va_t, const LowFunc *> Bodies;
  for (const auto &F : Originals)
    if (F.hasCompleteLiftCoverage() && F.UnsafeIndirectBranchAddresses.empty())
      Bodies.emplace(F.Entry, &F);
  std::map<va_t, std::set<uint64_t>> Unread;
  WordBorrows Proof(Image, Callees);
  std::vector<MedVar *> Padding;
  for (auto &F : Funcs) {
    if (F.CallClobbers.empty() || F.SkippedSSA || F.AnalysisOnly ||
        !F.CompleteLiftCoverage || !F.UnsafeIndirectBranchAddresses.empty())
      continue;
    std::optional<ValuesLeftByCalls> Left;
    std::optional<MedBlockIdIndex> Blocks;
    for (auto &Call : F.CallInfos) {
      if (Call.IsIndirect || Call.SourceCallHint ||
          Call.ArgumentsFromPrototype || Call.ArgumentsInCalleeRegisterOrder ||
          Call.FloatingRegisterArgCount > 0 || Call.Args.size() < 2 ||
          Call.Args.size() > Regs.size() ||
          !Call.StackArgumentOffsets.empty() || Call.OpIdx < 0)
        continue;
      const auto It = Callees.find(Call.TargetAddr);
      if (It == Callees.end())
        continue;
      const auto &Body = *It->second;
      if (Body.Params.size() != Call.Args.size() || Body.IsVariadic ||
          !Body.CompleteLiftCoverage || Body.SkippedSSA || Body.AnalysisOnly ||
          !Body.UnsafeIndirectBranchAddresses.empty() ||
          Body.AnalystStackFrame || Body.HasUnresolvedSEHFrame ||
          Body.SourceTypeHint || Body.SourceParametersBound ||
          !Body.IntegerArgumentRegisters.empty() ||
          Body.EntryKind != StackEntryKind::Call ||
          !Body.FPParamScalarBytes.empty() || !Body.MultiReturn.empty() ||
          (Body.ReturnType && Body.ReturnType->Size > sizeof(uint32_t)) ||
          Body.Blocks.empty() || !Body.Blocks.front().Preds.empty() ||
          Body.Blocks.front().StartAddr != Body.Entry ||
          Image.functionHasBytePatch(Body.Entry))
        continue;
      for (size_t I = 1; I < Body.Params.size(); ++I) {
        const auto &P = Body.Params[I];
        auto &Arg = Call.Args[I];
        if (P.Kind != MedVar::Param || P.RegOff != Regs[I] || P.Id < 0 ||
            Arg.Kind != MedVar::Reg || Arg.Size != sizeof(uint32_t))
          continue;
        if (!Left)
          Left.emplace(F);
        if (!Left->containsForRegister(Arg, Regs[I]))
          continue;
        if (!Blocks)
          Blocks.emplace(F);
        const auto *B = Blocks->first(Call.BlockId);
        if (!Blocks->unique() || !B ||
            static_cast<size_t>(Call.OpIdx) >= B->Ops.size())
          continue;
        const auto &Op = B->Ops[Call.OpIdx];
        if (Op.Opcode != NdOp::CALL || !Op.NumInputs || Op.IsTailCall ||
            !Op.Inputs[0].isConst() || Op.Inputs[0].ConstVal != Body.Entry ||
            Op.Output.Size > sizeof(uint32_t) || Op.SourceCallHint)
          continue;
        auto [At, Added] = Unread.try_emplace(Body.Entry);
        if (Added) {
          llvm::DenseSet<const MedOp *> Dropped;
          At->second = onlySaved(Body, Image.Arch, Image.abiFormat(), Regs,
                                 &Image, &Bodies, Dropped, &Proof);
        }
        if (At->second.count(Regs[I]))
          Padding.push_back(&Arg);
      }
    }
  }
  for (auto *Arg : Padding)
    *Arg = MedVar::makeConst(0, sizeof(uint32_t),
                             ConstantAddressProvenance::Scalar);
}

void bindARMSourceHandlerFrames(const BinaryImage &Image,
                                std::vector<MedFunc> &Funcs) {
  const bool Arm64 = Image.Arch == Arch::AArch64;
  if ((!Arm64 && Image.Arch != Arch::ARM) ||
      Image.abiFormat() != BinaryFormat::COFF || (Arm64 && Image.IsRelocatable))
    return;

  // The second parameter is entry SP on ARM and the parent's FP on ARM64.
  // Only use a register the parent has proved to hold one frame offset
  // throughout every protected range. Another parent, even one missing
  // from a selected decompilation, can give the same handler another frame.
  std::map<va_t, va_t> Owners;
  for (const ExceptionFunction &EH : Image.ExceptionMetadata.Functions) {
    if (!EH.SEH)
      continue;
    for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
      const va_t Target = Scope.FilterOrFinallyVA;
      if (!Target || (Scope.Kind != SEHScopeKind::Filter &&
                      Scope.Kind != SEHScopeKind::Finally))
        continue;
      auto [It, New] = Owners.emplace(Target, EH.CodeRange.Begin);
      if ((!New && It->second != EH.CodeRange.Begin) ||
          EH.ParseStatus != ExceptionParseStatus::Complete ||
          Scope.ParseStatus != ExceptionParseStatus::Complete ||
          EH.ownsCode(Target))
        It->second = InvalidVA;
    }
  }
  if (Owners.empty())
    return;
  if (Arm64) {
    // A normal call need not pass the frame in x1. Keep the calls
    // modelSEHLocalUnwindExits synthesized for this exact handler and
    // site: their argument setup is the dispatcher's own.
    for (const auto &Func : Funcs) {
      std::set<std::pair<va_t, va_t>> Dispatches;
      for (const auto &Exit : Func.SEHLocalUnwindExits)
        for (const auto &Handler : Exit.Handlers)
          Dispatches.emplace(Exit.CallAddr, Handler.Entry);
      for (const auto &Block : Func.Blocks)
        for (const auto &Op : Block.Ops) {
          if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
              !Op.Inputs[0].isConst())
            continue;
          const va_t Target = Op.Inputs[0].ConstVal;
          auto Owner = Owners.find(Target);
          if (Owner != Owners.end() && (Owner->second != Func.Entry ||
                                        !Dispatches.count({Op.Addr, Target})))
            Owners.erase(Owner);
        }
    }
  }
  using Bindings = std::map<uint64_t, SEHFuncletRegisterValue>;
  std::map<va_t, const Bindings *> Frames;
  std::map<va_t, const ExceptionFunction *> Bodies;
  for (const MedFunc &Parent : Funcs) {
    if (Parent.ExceptionMetadata && Parent.ExceptionMetadata->SEH &&
        !Bodies.emplace(Parent.Entry, &*Parent.ExceptionMetadata).second)
      Bodies[Parent.Entry] = nullptr;
    for (const auto &[Entry, Values] : Parent.SEHFuncletRegisters) {
      auto It = Owners.find(Entry);
      if (It != Owners.end() && It->second == Parent.Entry)
        if (!Frames.emplace(Entry, &Values).second)
          Frames[Entry] = nullptr;
    }
  }
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Registers = TRI.integerParamRegs(BinaryFormat::COFF);
  constexpr size_t FrameIndex = 1;
  const uint16_t Word = TRI.PointerSize;
  for (MedFunc &Callback : Funcs) {
    if (!Arm64)
      projectNestedARMFinallyScopes(Image, Callback, Bodies, Owners);
    const auto It = Frames.find(Callback.Entry);
    if (It == Frames.end() || !It->second || Callback.Blocks.empty() ||
        Image.functionHasBytePatch(Callback.Entry) || Callback.SourceTypeHint ||
        Callback.SourceParametersBound || Callback.IsVariadic ||
        Callback.Params.size() > FrameIndex + 1 ||
        Callback.TypedParams.size() != Callback.Params.size() ||
        !llvm::all_of(llvm::enumerate(Callback.Params), [&](const auto &Item) {
          // The abnormal-termination flag can be a byte or W0. Only
          // the second parameter must hold an entire frame address.
          const auto Size = Item.value().Size;
          return Item.value().RegOff == Registers[Item.index()] &&
                 (Size == Word ||
                  (Arm64 && Item.index() == 0 &&
                   (Size == sizeof(uint8_t) || Size == sizeof(uint32_t))));
        }))
      continue;

    // Every offset in the map is relative to the parent's entry SP.
    // A register whose value is not proved cannot serve as a frame base.
    int64_t Base = 0;
    if (Arm64) {
      const auto FP = It->second->find(TRI.FramePointer);
      if (FP == It->second->end() ||
          FP->second.ValueKind !=
              SEHFuncletRegisterValue::Kind::EntryStackOffset ||
          FP->second.Offset < std::numeric_limits<int32_t>::min() ||
          FP->second.Offset > std::numeric_limits<int32_t>::max())
        continue;
      Base = FP->second.Offset;
    }
    auto &Ops = Callback.Blocks.front().Ops;
    size_t Seeds = 0;
    while (Seeds < Ops.size() &&
           isEntryLiveInCopy(Ops[Seeds], Ops[Seeds].Output.RegOff))
      ++Seeds;
    // Leave the remaining live-in copies as a prefix and all instruction
    // and call indices unchanged. A renamed seed can have consumers of
    // both versions; replacing only the output would miss the other one.
    for (size_t I = Seeds; I-- > 0;) {
      const auto &V = Ops[I].Output;
      if (V.Size != Word || V.SSAVer != 0 || !TRI.isCalleeSaveReg(V.RegOff) ||
          (Arm64 ? V.RegOff < a64reg::X19 || V.RegOff > a64reg::X29
                 : V.RegOff < armreg::R4 || V.RegOff > armreg::R11))
        continue;
      const auto Value = It->second->find(V.RegOff);
      if (Value == It->second->end() ||
          Value->second.ValueKind !=
              SEHFuncletRegisterValue::Kind::EntryStackOffset ||
          Value->second.Offset < std::numeric_limits<int32_t>::min() ||
          Value->second.Offset > std::numeric_limits<int32_t>::max())
        continue;
      while (Callback.Params.size() <= FrameIndex) {
        size_t Index = Callback.Params.size();
        MedVar Parameter;
        Parameter.Kind = MedVar::Param;
        Parameter.TheArch = Image.Arch;
        Parameter.Size = Word;
        // The new input replaces the incoming value of this SSA seed.
        // A leading ABI placeholder has no defining register in the body.
        Parameter.Id = Index == FrameIndex ? V.Id : -1;
        Parameter.RegOff = Registers[Index];
        Callback.Params.push_back(Parameter);
        Callback.TypedParams.push_back(
            {"arg" + std::to_string(Index), NdType::makeInt(Word, false)});
      }
      const int64_t Offset = Value->second.Offset - Base;
      // The child may execute while this very callback is unwinding.
      // Its inherited value is relative to our frame argument, never to
      // the stack on which the dispatcher chose to run this callback.
      for (auto &[Child, Inherited] : Callback.SEHFuncletRegisters)
        for (auto &[Reg, Input] : Inherited)
          if (Input.ValueKind == SEHFuncletRegisterValue::Kind::EntryRegister &&
              Input.RegOff == V.RegOff) {
            Input.ValueKind = SEHFuncletRegisterValue::Kind::EntryArgument;
            Input.RegOff = Registers[FrameIndex];
            Input.Offset = Offset;
          }
      --Seeds;
      if (I != Seeds)
        std::swap(Ops[I], Ops[Seeds]);
      MedOp &Seed = Ops[Seeds];
      const uint64_t Bits = static_cast<uint64_t>(Offset);
      Seed.Opcode = Offset < 0 ? NdOp::INT_SUB : NdOp::INT_ADD;
      Seed.Inputs[0] = Callback.Params[FrameIndex];
      Seed.addInput(MedVar::makeConst(Offset < 0 ? 0u - Bits : Bits, Word,
                                      ConstantAddressProvenance::Scalar));
    }
  }
}

void exposeARMHandlerInputs(const BinaryImage &Image,
                            std::vector<MedFunc> &Funcs) {
  const bool Arm64 = Image.Arch == Arch::AArch64;
  if ((!Arm64 && Image.Arch != Arch::ARM) ||
      Image.abiFormat() != BinaryFormat::COFF || (Arm64 && Image.IsRelocatable))
    return;
  std::set<va_t> Standalone;
  std::map<va_t, ARMHandlerOwner> Owners;
  for (const ExceptionFunction &EH : Image.ExceptionMetadata.Functions) {
    // A shared scope table can list the same nested range both on the
    // original function and on the funclet that actually covers it.
    if (EH.SEH)
      for (const auto &Scope : EH.SEH->Scopes) {
        if (!Scope.FilterOrFinallyVA || !EH.ownsCode(Scope.GuardedRange))
          continue;
        auto [It, New] = Owners.try_emplace(Scope.FilterOrFinallyVA,
                                            EH.CodeRange.Begin, Scope.Kind);
        // Sharing a body between a filter and a finally changes the
        // first argument. Neither kind can establish a common signature.
        if ((Scope.Kind != SEHScopeKind::Finally &&
             (!Arm64 || Scope.Kind != SEHScopeKind::Filter)) ||
            EH.ParseStatus != ExceptionParseStatus::Complete ||
            Scope.ParseStatus != ExceptionParseStatus::Complete ||
            (!New && (It->second.Entry != EH.CodeRange.Begin ||
                      It->second.Kind != Scope.Kind)))
          It->second.Entry = InvalidVA;
      }
    if (EH.Cxx && EH.ParseStatus == ExceptionParseStatus::Complete &&
        isCxxPersonality(EH.Personality)) {
      for (const auto &Try : EH.Cxx->TryBlocks)
        for (const auto &Handler : Try.Handlers)
          if (Handler.HandlerVA)
            Standalone.insert(Handler.HandlerVA);
      for (const auto &Action : EH.Cxx->UnwindMap)
        if (Action.Kind == CxxUnwindAction::ActionKind::Direct &&
            Action.ActionVA)
          Standalone.insert(Action.ActionVA);
    }
  }
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Args = TRI.integerParamRegs(BinaryFormat::COFF);
  using Kind = SEHFuncletRegisterValue::Kind;
  std::map<va_t, uint64_t> Nested;
  for (const MedFunc &Parent : Funcs) {
    // The linker may leave a termination handler whose protected range
    // is empty. Such a range proves no frame offset. If the remaining
    // standalone leaf passes its inherited state to a runtime local
    // unwind, expose what it reads without assigning it a parent frame.
    if (Parent.ExceptionMetadata && Parent.Params.empty() &&
        Parent.ExceptionMetadata->Encoding ==
            (Arm64 ? ExceptionEncoding::ARM64Unpacked
                   : ExceptionEncoding::ARM32Packed) &&
        Parent.ExceptionMetadata->ParseStatus ==
            ExceptionParseStatus::Complete &&
        Parent.Blocks.size() == 1 && Parent.CallInfos.size() == 1 &&
        !Parent.CallInfos.front().IsIndirect &&
        !Owners.contains(Parent.Entry) &&
        !Image.functionHasBytePatch(Parent.CallInfos.front().TargetAddr) &&
        isLowSEHLocalUnwindCallee(Image, Parent.CallInfos.front().TargetAddr))
      Standalone.insert(Parent.Entry);
    if (!Arm64 &&
        (Parent.Params.size() != 2 || Parent.Params[1].RegOff != Args[1]))
      continue;
    for (const auto &[Entry, Values] : Parent.SEHFuncletRegisters) {
      const auto It = Owners.find(Entry);
      if (It == Owners.end() || It->second.Entry != Parent.Entry)
        continue;
      // A protected range can prove a single saved GPR without
      // proving X29. Use the GPR itself as the standalone source
      // input. Its parent still supplies the proven stack address.
      const auto FP = Values.find(TRI.FramePointer);
      if (Arm64 && FP != Values.end() &&
          FP->second.ValueKind != Kind::EntryRegister)
        continue;
      for (const auto &[Reg, Value] : Values) {
        const bool Inherited =
            Arm64 ? Value.ValueKind == Kind::EntryStackOffset &&
                        Reg >= a64reg::X19 && Reg <= a64reg::X28
                  : Value.ValueKind == Kind::EntryArgument &&
                        Value.RegOff == Args[1];
        if (Inherited && TRI.isCalleeSaveReg(Reg) &&
            !Nested.emplace(Entry, Reg).second)
          Nested[Entry] = kNoParamReg;
      }
    }
  }
  // A push of the register as data, by itself, only preserves it.
  const auto Reads = [](const MedFunc &Callback, const MedVar &V) {
    return llvm::any_of(Callback.Blocks, [&](const MedBlock &Block) {
      return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
        if (Op.Dead || isEntryLiveInCopy(Op, V.RegOff) || Op.PrologueSave)
          return false;
        for (unsigned J = 0; J < Op.NumInputs; ++J)
          if (Op.Inputs[J] == V && (Op.Opcode != NdOp::STORE || !J))
            return true;
        return false;
      });
    });
  };
  // The runtime can enter a second termination handler while the first
  // unwinds. Its parent's SP is not the protected function's SP. In the
  // standalone view name the actual inherited register, never a guessed
  // offset. Both owning scopes must be unambiguous even when neither
  // owner is in this selection. Ordinary calls below still take priority.
  if (Arm64) {
    for (const MedFunc &Leaf : Funcs) {
      const auto Parent = Owners.find(Leaf.Entry);
      if (Parent == Owners.end() || Parent->second.Entry == InvalidVA ||
          Parent->second.Entry == Leaf.Entry || Nested.contains(Leaf.Entry) ||
          !Leaf.CompleteLiftCoverage || Leaf.Blocks.empty() ||
          !Leaf.CallInfos.empty() || !Leaf.ExceptionMetadata ||
          Leaf.ExceptionMetadata->ParseStatus !=
              ExceptionParseStatus::Complete ||
          Leaf.ExceptionMetadata->SEH || Leaf.ExceptionMetadata->Cxx)
        continue;
      const auto Owner = Parent->second.Entry;
      const auto Outer = Owners.find(Owner);
      // A selected leaf can name the inherited register without assuming
      // an offset in a frame outside the selection. Its owner must still
      // be unambiguous in the complete scope table.
      const bool Alone = Funcs.size() == 1 && Outer == Owners.end() &&
                         Leaf.Blocks.size() == 1 && !Leaf.SkippedSSA &&
                         Leaf.Params.empty() &&
                         Leaf.UnsafeIndirectBranchAddresses.empty() &&
                         !Leaf.HasUnresolvedSEHFrame;
      if (Image.functionHasBytePatch(Owner) ||
          (!Alone &&
           (Parent->second.Kind != SEHScopeKind::Finally ||
            Outer == Owners.end() ||
            Outer->second.Kind != SEHScopeKind::Finally ||
            Outer->second.Entry == InvalidVA || Outer->second.Entry == Owner ||
            Outer->second.Entry == Leaf.Entry ||
            Image.functionHasBytePatch(Outer->second.Entry))))
        continue;
      std::optional<uint64_t> Input;
      for (const MedOp &Seed : Leaf.Blocks.front().Ops) {
        const MedVar &V = Seed.Output;
        if (!isEntryLiveInCopy(Seed, V.RegOff))
          break;
        if (V.Size != TRI.PointerSize || V.SSAVer || V.RegOff < a64reg::X19 ||
            V.RegOff > a64reg::X28 || !TRI.isCalleeSaveReg(V.RegOff) ||
            !Reads(Leaf, V))
          continue;
        if (Input) {
          Input.reset();
          break;
        }
        Input = V.RegOff;
      }
      if (Input)
        Nested.emplace(Leaf.Entry, *Input);
    }
  }
  if (Standalone.empty() && Nested.empty())
    return;
  // Stage every use before changing either side of the signature. Even
  // one ordinary call disqualifies the callback, regardless of scan order.
  ARMUnwindCalls Unwinds;
  for (auto &F : Funcs)
    collectARMHandlerCalls(Image, F, Owners, Standalone, Nested, Unwinds);
  const uint16_t Word = TRI.PointerSize;
  for (auto &Callback : Funcs) {
    const auto Child = Nested.find(Callback.Entry);
    if ((Child == Nested.end() && !Standalone.contains(Callback.Entry)) ||
        Callback.Blocks.empty() || Image.functionHasBytePatch(Callback.Entry) ||
        Callback.SourceTypeHint || Callback.SourceParametersBound ||
        Callback.IsVariadic ||
        Callback.TypedParams.size() != Callback.Params.size())
      continue;
    if (Child != Nested.end()) {
      if (Child->second == kNoParamReg ||
          (!Callback.Params.empty() &&
           Callback.Params.front().RegOff != Args[0]))
        continue;
      // Expose an inherited input on a filter only when it is a
      // complete leaf. Its parent folds the same read into __except.
      const auto Owner = Owners.find(Callback.Entry);
      if (Owner != Owners.end() && Owner->second.Kind == SEHScopeKind::Filter &&
          (!Callback.CompleteLiftCoverage || Callback.SkippedSSA ||
           Callback.Blocks.size() != 1 || !Callback.CallInfos.empty() ||
           !Callback.UnsafeIndirectBranchAddresses.empty() ||
           !Callback.ExceptionMetadata ||
           Callback.ExceptionMetadata->ParseStatus !=
               ExceptionParseStatus::Complete ||
           Callback.ExceptionMetadata->Cxx || Callback.ExceptionMetadata->SEH ||
           Image.functionHasBytePatch(Owner->second.Entry)))
        continue;
      // Preparing a selected parent a second time can recover X0/X29
      // again. Rebind those calls without appending another parameter.
      if (Callback.Params.size() == 2 && Arm64 &&
          Callback.Params[1].RegOff == Child->second &&
          Callback.Params[1].Size == Word) {
        bindARMUnwindCalls(Unwinds, Callback.Entry);
        continue;
      }
      if (Callback.Params.size() > 1)
        continue;
    }
    for (const MedOp &Seed : Callback.Blocks.front().Ops) {
      const MedVar &V = Seed.Output;
      if (!isEntryLiveInCopy(Seed, V.RegOff))
        break;
      if ((Child != Nested.end() && V.RegOff != Child->second) ||
          V.Size != Word || V.SSAVer || !TRI.isCalleeSaveReg(V.RegOff) ||
          (Arm64 ? V.RegOff < a64reg::X19 || V.RegOff > a64reg::X29
                 : V.RegOff < armreg::R4 || V.RegOff > armreg::R11) ||
          llvm::any_of(Callback.Params,
                       [&](const MedVar &P) { return P.RegOff == V.RegOff; }))
        continue;
      if (!Reads(Callback, V))
        continue;
      if (Child != Nested.end() && Callback.Params.empty()) {
        // Preserve the exception pointers or abnormal-exit flag in X0.
        MedVar Flag;
        Flag.Kind = MedVar::Param;
        Flag.TheArch = Image.Arch;
        Flag.Id = -1;
        Flag.RegOff = Args[0];
        Flag.Size = Word;
        Callback.Params.push_back(Flag);
        Callback.TypedParams.push_back({"arg0", NdType::makeInt(Word, false)});
      }
      if (Child != Nested.end())
        bindARMUnwindCalls(Unwinds, Callback.Entry);
      MedVar Param = V;
      Param.Kind = MedVar::Param;
      Callback.Params.push_back(Param);
      Callback.TypedParams.push_back(
          {std::string("parent_") + (Arm64 ? getAArch64RegName(V.RegOff, Word)
                                           : getARMRegName(V.RegOff, Word)),
           NdType::makeInt(Word, false)});
    }
  }
}

} // namespace neverd::med_calling_conv_detail
