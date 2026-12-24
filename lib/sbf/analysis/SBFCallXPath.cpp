//===- SBFCallXPath.cpp - Path-conditional CALLX bounds ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sbf/analysis/SBFCallXPath.h"

#include "SBFCallXRouteFacts.h"

#include "neverd/sbf/SBFConstants.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFSemantics.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <optional>

namespace neverd::sbf {
namespace {

/// Equalities between unknown register values along this particular path.
/// Each member carries the complete set, so overwriting the register that
/// introduced a copy doesn't break equality between the surviving copies.
class PathEqualities {
  using Members = std::bitset<kRegisterCount>;
  std::array<Members, kRegisterCount> Groups{};

public:
  void forget(unsigned Reg) {
    if (Groups[Reg].none())
      return;
    for (auto &Group : Groups)
      Group.reset(Reg);
    Groups[Reg].reset();
  }

  void join(unsigned A, unsigned B) {
    Members Group = Groups[A] | Groups[B];
    Group.set(A).set(B);
    for (unsigned R = 0; R < kRegisterCount; ++R)
      if (Group[R])
        Groups[R] = Group;
  }

  void bind(MachineState &State, unsigned Reg, RegisterValue Constant) {
    Members Group = Groups[Reg];
    Group.set(Reg);
    for (unsigned R = 0; R < kRegisterCount; ++R)
      if (Group[R]) {
        State.Registers[R] = Constant;
        Groups[R].reset();
      }
  }

  std::optional<bool> reflexiveResult(const MedInstruction &I) const {
    if (I.Semantics.Source != OperandSourceKind::SourceRegister ||
        !Groups[I.Dst][I.Src])
      return I.reflexiveComparisonResult();
    // Use the same predicate rules as a self-comparison. JSET still
    // depends on the bits of the shared value.
    MedInstruction Same = I;
    Same.Src = Same.Dst;
    return Same.reflexiveComparisonResult();
  }

  void transfer(const MedInstruction &I, const MachineState &Before) {
    if (!I.Semantics.WritesDestination)
      return;
    const bool Copy = I.Op == Operation::Mov &&
                      I.Width == kDoubleWordBitWidth &&
                      I.Semantics.Source == OperandSourceKind::SourceRegister;
    if (Copy && I.Dst == I.Src)
      return;
    forget(I.Dst);
    if (Copy && Before[I.Src].ValueKind == RegisterValue::Kind::Unknown)
      join(I.Dst, I.Src);
  }
};

/// Route frames a value may address under frame discipline: bit D is the
/// frame of the route's D-th active guest call, the first listed slot's frame
/// being bit 0.
using FrameMask = uint64_t;

/// Frame-discipline bookkeeping for one route replay.
///
/// The premise is that a pointer derived from a frame by arithmetic stays
/// inside that frame and that no code names a stack address by constant. A
/// callee the route passes over, and a store through an address the route does
/// not determine, can then reach a route frame only through a pointer into it
/// that left the frame: one stored outside it, or live in r0-r9 at a call the
/// route passes over. Such a frame is exposed for the rest of the route; the
/// others keep their typed facts across the call or store.
class FrameDiscipline {
public:
  FrameDiscipline(const SBFProgram &Program, const MachineState &State)
      : Size(Program.Config.StackFrameSize) {
    Tops.push_back(State[kFramePointerRegister]);
  }

  /// Whether every active route frame has a known frame-relative extent.
  bool usable() const {
    return llvm::all_of(Tops, [](const RegisterValue &Top) {
      return Top.ValueKind == RegisterValue::Kind::StackAddress;
    });
  }

  FrameMask of(const MachineState &State, unsigned Register) const {
    return Masks[Register] | derived(State[Register]);
  }

  /// The route enters a guest: its frame becomes the next bit. A callee sees
  /// the argument registers; r6-r9 and r10 are restored on its return.
  void enter(const MachineState &State) {
    Saved.push_back({Masks[6], Masks[7], Masks[8], Masks[9]});
    Tops.push_back(State[kFramePointerRegister]);
    Masks[kReturnRegister] = 0;
  }

  void leave() {
    Tops.pop_back();
    const auto Restored = Saved.pop_back_val();
    std::copy(Restored.begin(), Restored.end(), Masks.begin() + 6);
  }

  /// Apply the provenance transfer of one non-call instruction. \p Before is
  /// the state the instruction reads; the shared transfer runs separately.
  void transfer(const MedInstruction &I, const MachineState &Before) {
    if (I.Op == Operation::Store) {
      const FrameMask Value =
          I.Semantics.Source == OperandSourceKind::SourceRegister
              ? of(Before, I.Src)
              : 0;
      const auto Address = memoryAddress(Before[I.Dst], I.Offset);
      if (!Address || Address->ValueKind != RegisterValue::Kind::StackAddress) {
        Exposed |= Value;
        return;
      }
      const FrameMask Home = derived(*Address);
      Exposed |= Value & ~Home;
      const unsigned Width = I.Width / kBitsPerByte;
      const va_t Word = Address->Value & ~va_t{7};
      if (Width == sizeof(uint64_t) && Address->Value == Word) {
        if (Value)
          Stored[Word] = Value;
        else
          Stored.erase(Word);
      } else if (Value) {
        Stored[Word] |= Value;
        Stored[(Address->Value + Width - 1) & ~va_t{7}] |= Value;
      }
      return;
    }
    if (I.Op == Operation::Load) {
      FrameMask Loaded = 0;
      const auto Address = memoryAddress(Before[I.Src], I.Offset);
      if (Address && Address->ValueKind == RegisterValue::Kind::StackAddress) {
        const unsigned Width = I.Semantics.MemoryWidth / kBitsPerByte;
        for (va_t Word = Address->Value & ~va_t{7};
             Word < Address->Value + Width; Word += 8)
          if (auto It = Stored.find(Word); It != Stored.end())
            Loaded |= It->second;
      } else if (const FrameMask Base = of(Before, I.Src)) {
        // An undetermined offset into these frames may read any word there.
        for (const auto &[Word, Mask] : Stored)
          if (derived({RegisterValue::Kind::StackAddress, Word, 0}) & Base)
            Loaded |= Mask;
      }
      Masks[I.Dst] = Loaded;
      return;
    }
    if (I.Op == Operation::Mov) {
      Masks[I.Dst] = I.Semantics.Source == OperandSourceKind::SourceRegister
                         ? of(Before, I.Src)
                         : 0;
      return;
    }
    if (I.Semantics.Terminator != TerminatorKind::None)
      return;
    if (I.Op == Operation::LoadImm) {
      Masks[I.Dst] = 0;
      return;
    }
    // Arithmetic keeps every frame either operand may address, including
    // 32-bit halves that a later combination can reassemble.
    if (I.Semantics.WritesDestination)
      Masks[I.Dst] = of(Before, I.Dst) |
                     (I.Semantics.Source == OperandSourceKind::SourceRegister
                          ? of(Before, I.Src)
                          : 0);
  }

  /// A store through an undetermined address: a frame-derived base stays in
  /// its frames; any other base reaches only exposed frames and the heap.
  void forgetStore(const MedInstruction &I, MachineState &State) {
    if (I.Semantics.Source == OperandSourceKind::SourceRegister)
      Exposed |= of(State, I.Src);
    if (const FrameMask Base = of(State, I.Dst)) {
      State.Scratch.Memory.clear();
      for (unsigned D = 0; D < Tops.size(); ++D)
        if (Base & (FrameMask{1} << D))
          State.Scratch.Values.invalidate(
              RegisterValue{RegisterValue::Kind::StackAddress, low(D), 0},
              Size);
      return;
    }
    keepUnexposed(State);
  }

  /// A guest call the route passes over. Everything it is handed is exposed.
  void forgetCall(MachineState &State) {
    for (unsigned Register = 0; Register < kFramePointerRegister; ++Register)
      Exposed |= of(State, Register);
    keepUnexposed(State);
    for (unsigned Register = 0; Register <= kArgumentRegisters.back();
         ++Register)
      Masks[Register] = 0;
  }

  /// A host call writes only its argument windows (applied by the shared
  /// transfer), but one that reads and writes memory can copy a stored frame
  /// pointer anywhere. A cross-program invocation runs in another VM.
  void hostCall(const MedInstruction &I) {
    if (!I.Syscall ||
        (hasEffect(I.Syscall->Effects, SyscallEffect::ReadsMemory) &&
         hasEffect(I.Syscall->Effects, SyscallEffect::WritesMemory) &&
         !hasEffect(I.Syscall->Effects, SyscallEffect::CPI)))
      for (const auto &[Word, Mask] : Stored)
        Exposed |= Mask;
    for (unsigned Register = 0; Register <= kArgumentRegisters.back();
         ++Register)
      Masks[Register] = 0;
  }

private:
  uint64_t Size;
  llvm::SmallVector<RegisterValue, 8> Tops;
  llvm::SmallVector<std::array<FrameMask, 4>, 8> Saved;
  std::array<FrameMask, kRegisterCount> Masks{};
  std::map<va_t, FrameMask> Stored;
  FrameMask Exposed = 0;

  va_t top(unsigned D) const {
    return Tops[D].Value + static_cast<uint64_t>(Tops[D].Offset);
  }
  va_t low(unsigned D) const { return top(D) - Size; }

  FrameMask derived(const RegisterValue &Value) const {
    if (Value.ValueKind != RegisterValue::Kind::StackAddress)
      return 0;
    const va_t Address = Value.Value + static_cast<uint64_t>(Value.Offset);
    FrameMask Mask = 0;
    for (unsigned D = 0; D < Tops.size(); ++D)
      if (low(D) <= Address && Address <= top(D))
        Mask |= FrameMask{1} << D;
    return Mask;
  }

  void keepUnexposed(MachineState &State) {
    const StoredRegisterMemory Before = State.Scratch.Values;
    State.Scratch.Values.clear();
    State.Scratch.Memory.clear();
    State.Scratch.Values.includeCells(Before, [&](const RegisterValue &Cell) {
      if (Cell.ValueKind != RegisterValue::Kind::StackAddress)
        return false;
      for (unsigned D = 0; D < Tops.size(); ++D)
        if (!(Exposed & (FrameMask{1} << D)) && low(D) <= Cell.Value &&
            Cell.Value < top(D))
          return true;
      return false;
    });
  }
};

llvm::Expected<std::optional<size_t>>
replayPath(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots,
           MachineState &State, bool AcrossCalls,
           std::optional<size_t> AssumedCallbackStep,
           bool AssumeFrameDiscipline = false,
           callx::RouteFacts *Conditions = nullptr) {
  if (AssumedCallbackStep &&
      (Slots.empty() || *AssumedCallbackStep >= Slots.size() - 1))
    return llvm::createStringError(
        "callback step must precede the final CALLX");
  PathEqualities Equalities;
  std::optional<FrameDiscipline> Frames;
  if (AssumeFrameDiscipline) {
    // The premise is checked on traces of programs whose automatic frames
    // are separated by unmapped gaps; contiguous or manual frames place a
    // neighbour's frame within reach of a small displacement.
    if (AssumedCallbackStep ||
        !versionHasFeature(Program.Low.TheVersion,
                           VersionFeature::StackFrameGaps) ||
        versionHasFeature(Program.Low.TheVersion,
                          VersionFeature::ManualStackFrames) ||
        Program.Config.MaxCallDepth > 64)
      return llvm::createStringError(
          "frame discipline requires gapped "
          "automatic frames and no assumed callback");
    Frames.emplace(Program, State);
    if (!Frames->usable())
      return llvm::createStringError(
          "frame discipline requires a frame-relative frame pointer");
  }
  struct Caller {
    size_t ReturnSlot;
    std::array<RegisterValue, kCalleeSavedRegisterCount + 1> Saved;
  };
  llvm::SmallVector<Caller, 4> Callers;
  auto ForgetFrame = [&] {
    const uint64_t Size = Program.Config.StackFrameSize;
    const auto Base = memoryAddress(State[kFramePointerRegister],
                                    -static_cast<int64_t>(Size));
    if (!Base || versionHasFeature(Program.Low.TheVersion,
                                   VersionFeature::ManualStackFrames)) {
      State.Scratch.clear();
      return;
    }
    State.Scratch.Memory.clear();
    State.Scratch.Values.invalidate(*Base, Size);
  };
  // The multi-route query already has a bounded index. Ordinary path
  // clients still need no image-sized allocation for a short route.
  auto instruction = [&](size_t Slot) -> const MedInstruction * {
    if (Conditions)
      return Conditions->instruction(Slot);
    const auto &Instructions = Program.Med.Instructions;
    auto It = llvm::lower_bound(Instructions, Slot,
                                [](const MedInstruction &I, size_t Position) {
                                  return I.Slot < Position;
                                });
    return It != Instructions.end() && It->Slot == Slot ? &*It : nullptr;
  };
  for (size_t Step = 0; Step < Slots.size(); ++Step) {
    const size_t Slot = Slots[Step];
    const auto *It = instruction(Slot);
    if (!It || Program.Low.Instructions[Slot].isInvalid())
      return llvm::createStringError(
          "invalid instruction in CALLX path at step %zu", Step);
    const bool AssumeEntry = AssumedCallbackStep == Step;
    if (AssumeEntry &&
        (Slot == Slots.back() || It->Op != Operation::CallX ||
         It->Call != CallKind::Indirect ||
         State[It->CallRegister].ValueKind != RegisterValue::Kind::Unknown ||
         Slots[Step + 1] == Slot + It->SlotWidth))
      return llvm::createStringError(
          "expected a distinct unresolved guest CALLX at callback step %zu",
          Step);
    if (Step + 1 == Slots.size()) {
      if (It->Op != Operation::CallX)
        return llvm::createStringError(
            "CALLX path must end at a CALLX instruction");
      const auto &Value = State[It->CallRegister];
      if (Value.ValueKind != RegisterValue::Kind::Constant)
        return std::optional<size_t>{};
      return rawCallXTargetSlot(Value.Value, Program.Low.TextAddress,
                                Program.Low.Instructions.size());
    }
    if (!AcrossCalls &&
        (It->Call != CallKind::None || It->Op == Operation::Exit))
      return llvm::createStringError("intermediate call or return at slot %zu",
                                     Slot);

    const size_t Next = Slots[Step + 1];
    const size_t Fallthrough = Slot + It->SlotWidth;
    if (Conditions && (It->Call != CallKind::None || It->Op == Operation::Exit))
      Conditions->boundary();
    if (It->Op == Operation::Exit) {
      if (Callers.empty() || Callers.back().ReturnSlot != Next)
        return llvm::createStringError("unmatched return at slot %zu", Slot);
      // Restored registers name caller values, not their callee copies.
      Equalities = {};
      ForgetFrame();
      llvm::copy(Callers.back().Saved,
                 State.Registers.begin() + kFirstCalleeSavedRegister);
      Callers.pop_back();
      if (Frames)
        Frames->leave();
      continue;
    }
    if (It->Call != CallKind::None) {
      if (Conditions &&
          !Conditions->permitsCall(*It, State, Next == Fallthrough))
        return llvm::createStringError(
            "impossible CALLX route transition at slot %zu", Slot);
      std::optional<size_t> Target = It->CallTarget;
      if (AssumeEntry) {
        // The next iteration validates the instruction boundary. Even on
        // this edge the callee register need not be an exact entry address.
        Target = Next;
      } else if (It->Op == Operation::CallX) {
        const auto &Callee = State[It->CallRegister];
        Target = Callee.ValueKind == RegisterValue::Kind::Constant
                     ? rawCallXTargetSlot(Callee.Value, Program.Low.TextAddress,
                                          Program.Low.Instructions.size())
                     : std::nullopt;
      }
      if (Next == Fallthrough) {
        if (Conditions)
          Conditions->skip(Step, *It, Target, State);
        if (Target == Fallthrough)
          return llvm::createStringError("ambiguous call edge at slot %zu",
                                         Slot);
        if (It->Call != CallKind::Internal && It->Call != CallKind::Indirect &&
            It->Call != CallKind::Syscall)
          return llvm::createStringError("unresolved call at slot %zu", Slot);
        for (unsigned R = 0; R < callClobberedRegisterCount(It->Call); ++R)
          Equalities.forget(R);
        // The contract supplies a normal return. The shared transfer applies
        // the appropriate clobbers and retains only certified scratch facts.
        // Under frame discipline a passed-over guest keeps unexposed frames.
        if (Conditions && It->Call != CallKind::Syscall &&
            Conditions->preserve(*It, State)) {
          applyRegisterTransfer(*It, State.Registers, Program.ExecutableImage,
                                &State.Scratch.Values);
        } else if (Frames && It->Call != CallKind::Syscall) {
          Frames->forgetCall(State);
          applyRegisterTransfer(*It, State.Registers, Program.ExecutableImage,
                                &State.Scratch.Values);
        } else {
          if (Frames)
            Frames->hostCall(*It);
          applyTransfer(*It, State, Program.ExecutableImage,
                        ScratchLoadPolicy::ProvenValues);
        }
      } else {
        if (!Target || Next != *Target ||
            (It->Call != CallKind::Internal && It->Call != CallKind::Indirect))
          return llvm::createStringError("unproven call edge at slot %zu",
                                         Slot);
        if (Callers.size() + 1 >= Program.Config.MaxCallDepth)
          return llvm::createStringError(
              "route exceeds the VM call depth at slot %zu", Slot);
        // A guest descent starts a separate set of path-local equalities.
        Equalities = {};
        Caller &Frame = Callers.emplace_back();
        Frame.ReturnSlot = Fallthrough;
        std::copy(State.Registers.begin() + kFirstCalleeSavedRegister,
                  State.Registers.end(), Frame.Saved.begin());
        // Legacy dispatch may perform a host operation before guest entry.
        if (It->Dispatch == CallDispatchPolicy::LegacyRuntimeThenFunction &&
            Program.isSyscallRegistered(static_cast<uint32_t>(It->Immediate)))
          State = {};
        State.Registers[kReturnRegister] = {};
        pushAbstractFrame(State.Registers, Program);
        ForgetFrame();
        if (Frames) {
          Frames->enter(State);
          if (!Frames->usable())
            Frames.reset(); // A legacy host dispatch reset the frame pointer.
        }
      }
      continue;
    }
    bool Allowed = Next == Fallthrough;
    if (It->Op == Operation::Jump) {
      Allowed = It->BranchTarget == Next;
    } else if (It->Semantics.Terminator == TerminatorKind::ConditionalJump) {
      const auto &Left = State[It->Dst];
      const bool RegisterSource =
          It->Semantics.Source == OperandSourceKind::SourceRegister;
      const auto Right =
          RegisterSource
              ? State[It->Src]
              : RegisterValue{
                    RegisterValue::Kind::Constant,
                    normalizeImmediate(It->Immediate, It->Semantics.Immediate)};
      const auto Selected =
          Conditions ? Conditions->branch(*It, State) : std::nullopt;
      if (Conditions && !Selected && It->BranchTarget != Fallthrough)
        Conditions->Choices.push_back(Step);
      if (Selected)
        Allowed = *Selected ? It->BranchTarget == Next : Next == Fallthrough;
      else if (auto Reflexive = Equalities.reflexiveResult(*It))
        Allowed = *Reflexive ? It->BranchTarget == Next : Next == Fallthrough;
      else if (Left.ValueKind == RegisterValue::Kind::Constant &&
               Right.ValueKind == RegisterValue::Kind::Constant)
        Allowed =
            evaluateBranchCondition(It->Op, It->Width, Left.Value, Right.Value)
                ? It->BranchTarget == Next
                : Next == Fallthrough;
      else {
        Allowed |= It->BranchTarget == Next;
        // The slot sequence distinguishes the comparison outcomes only
        // when the two edges have different destinations. A 32-bit guard
        // cannot supply the high bits of a guest address.
        if (Allowed && It->Width == kDoubleWordBitWidth &&
            It->BranchTarget != Fallthrough &&
            ((It->Op == Operation::Eq && It->BranchTarget == Next) ||
             (It->Op == Operation::Ne && Next == Fallthrough))) {
          if (Left.ValueKind == RegisterValue::Kind::Unknown &&
              Right.ValueKind == RegisterValue::Kind::Constant)
            Equalities.bind(State, It->Dst, Right);
          else if (RegisterSource &&
                   Right.ValueKind == RegisterValue::Kind::Unknown &&
                   Left.ValueKind == RegisterValue::Kind::Constant)
            Equalities.bind(State, It->Src, Left);
          else if (RegisterSource &&
                   Left.ValueKind == RegisterValue::Kind::Unknown &&
                   Right.ValueKind == RegisterValue::Kind::Unknown)
            Equalities.join(It->Dst, It->Src);
        }
      }
    }
    if (!Allowed) {
      if (Conditions)
        Conditions->Conflict = Step;
      return llvm::createStringError(
          "inconsistent path successor after slot %zu", Slot);
    }
    if (Frames) {
      Frames->transfer(*It, State);
      if (It->Op == Operation::Store &&
          !memoryAddress(State[It->Dst], It->Offset)) {
        Frames->forgetStore(*It, State);
        continue;
      }
    }
    Equalities.transfer(*It, State);
    if (Conditions)
      Conditions->transfer(*It, State);
    else if (AcrossCalls)
      applyTransfer(*It, State, Program.ExecutableImage,
                    ScratchLoadPolicy::ProvenValues);
    else
      applyRegisterTransfer(*It, State.Registers, Program.ExecutableImage);
  }
  return llvm::createStringError("empty CALLX path");
}
} // namespace

llvm::Expected<std::optional<size_t>>
callx::verifyRoute(const SBFProgram &P, llvm::ArrayRef<unsigned> Route,
                   MachineState &State, callx::RouteFacts &Facts) {
  const ScopedRouteScratchCells Cells(kCallXRouteModeledScratchCells);
  return replayPath(P, Route, State, true, std::nullopt, false, &Facts);
}

llvm::Expected<std::optional<size_t>>
proveCallXPath(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots) {
  MachineState State;
  return replayPath(Program, Slots, State, false, std::nullopt);
}

llvm::Expected<std::optional<size_t>>
proveCallXRoute(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots,
                const MachineState *Initial,
                std::optional<size_t> AssumedCallbackStep,
                bool AssumeFrameDiscipline) {
  if (AssumeFrameDiscipline && Initial)
    return llvm::createStringError(
        "frame discipline does not combine with a trace origin");
  MachineState State;
  if (Initial)
    State = *Initial;
  const auto Limit =
      frameTranslationLimit(Program.Low.TheVersion, Program.Config);
  State.Scratch.Values.setFrameTranslationLimit(Limit);
  if (Limit &&
      State[kFramePointerRegister].ValueKind == RegisterValue::Kind::Unknown)
    State.Registers[kFramePointerRegister] =
        programEntryRegisterFacts(Program)[kFramePointerRegister];
  const ScopedRouteScratchCells Cells(kCallXRouteModeledScratchCells);
  return replayPath(Program, Slots, State, true, AssumedCallbackStep,
                    AssumeFrameDiscipline);
}
} // namespace neverd::sbf
