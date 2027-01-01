//===- MIPSTimingCheck.cpp - Code that keeps to a pipeline ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Follows the results that are still on their way through a function's graph
/// with the schedule an evaluator of the same processor keeps
/// (HistoricalSchedule). What is on its way depends on the last instructions
/// alone, so a block is entered in few different states.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/MIPS/MIPSTimingCheck.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/MIPS/MIPSHistoricalSchedule.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <map>
#include <utility>

namespace neverd::mips {
namespace {

/// Whether \p Word is a branch that skips its delay slot where it is not
/// taken.
bool skipsItsSlot(uint32_t Word) {
  const unsigned Op = Word >> 26, RS = Word >> 21 & 31, RT = Word >> 16 & 31;
  switch (Op) {
  case 1: // BLTZL, BGEZL and the two that link
    return (RT & ~0x11u) == 2;
  case 17: // BC1FL, BC1TL
    return RS == 8 && (RT & 2);
  default: // BEQL, BNEL, BLEZL, BGTZL
    return Op >= 20 && Op <= 23;
  }
}

class Check {
public:
  Check(const BinaryImage &Image, llvm::ArrayRef<TimedRun> Runs)
      : Image(Image), Runs(Runs), Entered(Runs.size()) {}

  std::optional<va_t> run(uint32_t Entry) {
    std::vector<uint8_t> IsLedTo(Runs.size());
    for (const TimedRun &Run : Runs)
      for (const uint32_t To : Run.Next)
        IsLedTo[To] = 1;
    for (uint32_t I = 0; I < Runs.size(); ++I)
      if (I == Entry || !IsLedTo[I])
        enter(I, {});
    while (!Pending.empty()) {
      auto [Run, State] = std::move(Pending.back());
      Pending.pop_back();
      if (const auto Hazard = follow(Runs[Run], State))
        return Hazard;
    }
    return std::nullopt;
  }

private:
  std::optional<uint32_t> wordAt(va_t Address) const {
    const uint8_t *Bytes = Image.readVA(Address, sizeof(uint32_t));
    if (!Bytes)
      return std::nullopt;
    return readTargetEndian<uint32_t>(Bytes, archLittleEndian(Image.Arch));
  }

  /// Go on in the run \p Run while \p State is on its way.
  void enter(uint32_t Run, const HistoricalSchedulingState &State) {
    if (llvm::is_contained(Entered[Run], State))
      return;
    Entered[Run].push_back(State);
    Pending.push_back({Run, State});
  }

  /// Run the instruction at \p Address. False if it needs what is not there.
  bool step(va_t Address, HistoricalSchedulingState &State) const {
    const auto Word = wordAt(Address);
    auto Schedule =
        HistoricalSchedule::fromSnapshot(Image.MIPS->HistoricalISA, State);
    if (!Word || !Schedule)
      return false;
    if (!historicalInstructionTiming(*Word, Image.MIPS->HistoricalISA,
                                     PairedRegisters)) {
      const bool AllThere = State == HistoricalSchedulingState();
      State = {};
      return AllThere;
    }
    if (!Schedule->beginPhysical(Address, *Word, PairedRegisters) ||
        !Schedule->retire(Address))
      return false;
    State = Schedule->snapshot();
    return true;
  }

  /// The instruction of the callee at \p Entry that needs what \p State has
  /// not delivered: nothing is late by more than two instructions, and what
  /// stays unknown for longer is no value a function is handed.
  std::optional<va_t> findInCallee(va_t Entry,
                                   HistoricalSchedulingState State) const {
    constexpr unsigned LongestDelay = 2;
    if (Entry % 4 || !Image.readVA(Entry, 4 * LongestDelay))
      return std::nullopt;
    for (va_t At = Entry;
         At != Entry + 4 * LongestDelay && State != HistoricalSchedulingState();
         At += 4)
      if (!step(At, State))
        return At;
    return std::nullopt;
  }

  std::optional<va_t> follow(const TimedRun &Run,
                             HistoricalSchedulingState State) {
    HistoricalSchedulingState BeforeLast = State;
    llvm::ArrayRef<TimedCall> Calls = Run.Calls;
    for (uint32_t I = 0;; ++I) {
      for (; !Calls.empty() && Calls.front().Behind <= I;
           Calls = Calls.drop_front()) {
        if (const auto Hazard = findInCallee(Calls.front().Callee, State))
          return Hazard;
        if (!Calls.front().MayNotBeMade)
          State = BeforeLast = {};
      }
      if (I == Run.Instructions.size())
        break;
      BeforeLast = State;
      if (!step(Run.Instructions[I], State))
        return Run.Instructions[I];
    }

    const size_t Count = Run.Instructions.size();
    const auto Branch =
        Count > 1 ? wordAt(Run.Instructions[Count - 2]) : std::nullopt;
    const bool MaySkip = Branch && skipsItsSlot(*Branch);
    for (const uint32_t To : Run.Next) {
      const std::vector<va_t> &Next = Runs[To].Instructions;
      // The way on behind the slot is the one that skips it, unless the
      // branch leads there as well.
      const bool Skips = MaySkip && !Next.empty() &&
                         Next.front() == Run.Instructions.back() + 4;
      if (Skips)
        enter(To, BeforeLast);
      if (!Skips || static_cast<int16_t>(*Branch) == 1)
        enter(To, State);
    }
    return std::nullopt;
  }

  const BinaryImage &Image;
  llvm::ArrayRef<TimedRun> Runs;
  const bool PairedRegisters = Image.MIPS->hasScalarFP32ABI(Image.Arch);
  /// What was on its way when a run was entered.
  std::vector<std::vector<HistoricalSchedulingState>> Entered;
  std::vector<std::pair<uint32_t, HistoricalSchedulingState>> Pending;
};

} // namespace

bool deliversLate(const BinaryImage &Image) {
  return Image.MIPS && !Image.MIPS->R5900 && Image.MIPS->HistoricalISA >= 1 &&
         Image.MIPS->HistoricalISA <= 3;
}

std::optional<va_t> findTimingHazard(const BinaryImage &Image,
                                     llvm::ArrayRef<TimedRun> Runs,
                                     uint32_t Entry) {
  return deliversLate(Image) ? Check(Image, Runs).run(Entry) : std::nullopt;
}

std::optional<va_t> findTimingHazard(const BinaryImage &Image,
                                     const LowFunc &Func) {
  if (!deliversLate(Image))
    return std::nullopt;
  std::map<int, uint32_t> Numbers;
  for (const LowBlock &Block : Func.Blocks)
    Numbers.emplace(Block.Id, static_cast<uint32_t>(Numbers.size()));
  std::vector<TimedRun> Runs;
  Runs.reserve(Func.Blocks.size());
  uint32_t Entry = 0;
  for (const LowBlock &Block : Func.Blocks) {
    if (Block.StartAddr == Func.Entry)
      Entry = static_cast<uint32_t>(Runs.size());
    TimedRun &Run = Runs.emplace_back();
    for (const LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
      Boundary.forEachPhysicalInstruction([&](va_t Address, uint16_t Size) {
        if (Size)
          Run.Instructions.push_back(Address);
      });
      const LowInstructionControl Control = Boundary.Control;
      if (Control != LowInstructionControl::Call &&
          Control != LowInstructionControl::TailCall &&
          Control != LowInstructionControl::ConditionalCall)
        continue;
      TimedCall &Call = Run.Calls.emplace_back();
      Call.Behind = static_cast<uint32_t>(Run.Instructions.size());
      Call.MayNotBeMade = Control == LowInstructionControl::ConditionalCall;
      for (const LowOp &Op : llvm::ArrayRef<LowOp>(Block.Ops).slice(
               Boundary.FirstOp, Boundary.OpCount))
        if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::BRANCH) &&
            Op.Inputs[0].isConst())
          Call.Callee = Op.Inputs[0].Offset;
    }
    for (const int To : Block.Succs)
      if (const auto It = Numbers.find(To); It != Numbers.end())
        Run.Next.push_back(It->second);
  }
  return findTimingHazard(Image, Runs, Entry);
}

std::string timingHazardText(va_t Address) {
  return "the instruction at 0x" + llvm::utohexstr(Address) +
         " uses a register before the processor has delivered it";
}

} // namespace neverd::mips
