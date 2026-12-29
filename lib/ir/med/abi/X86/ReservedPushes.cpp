//===- ReservedPushes.cpp - i386 pushes that only make room ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Drops the store of an i386 push that only makes room on the stack.
///
/// `push ecx` takes a word from the stack in one byte of code where
/// `sub esp, 4` needs three, so MSVC, GCC and Clang make room for a local or
/// for a floating argument with it.  What ECX held is nobody's value there.
/// Read as one, it makes ECX a parameter of a function whose callers never set
/// it.
///
/// None of the three stores a parameter that way: one that lives in memory has
/// a store of its own behind the push (`push ecx; mov [ebp-4], ecx`).  So a
/// push of a register that calls may change does one of three things.  It
/// passes a call an argument, it keeps the value for a pop or a load that
/// brings it back, or it makes room for what is stored there next.
///
//===----------------------------------------------------------------------===//

#include "StackArgumentReach.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedOwnFramePlaces.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

namespace med_calling_conv_detail {

namespace {

/// Which values are what a register held when the function was entered.
class EntryValues {
public:
  explicit EntryValues(const MedFunc &Func) {
    // MedSSA numbers a register's first write zero where no value enters in
    // it, as it numbers the value that enters.
    const auto Define = [&](const MedVar &V) {
      if (V.Kind == MedVar::Reg && V.SSAVer == 0)
        Defined.insert(valueKey(V));
    };
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        Define(Phi.Output);
      for (const MedOp &Op : Block.Ops)
        Define(Op.Output);
    }
    for (const MedOp &Op : Func.Blocks.front().Ops) {
      if (Op.Opcode != NdOp::COPY)
        break;
      if (isEntryLiveInCopy(Op, Op.Output.RegOff)) {
        Copied.insert(valueKey(Op.Output));
        Copied.insert(valueKey(Op.Inputs[0]));
      }
    }
  }

  bool holds(const MedVar &V) const {
    if (V.Kind != MedVar::Reg)
      return false;
    const ValueKey Key = valueKey(V);
    return Copied.contains(Key) || (V.SSAVer <= 0 && !Defined.contains(Key));
  }

private:
  ValueSet Defined, Copied;
};

constexpr int64_t WordBytes = sizeof(uint32_t);

/// The definition of \p V among the operations of its own instruction before
/// the one at \p Index.
const MedOp *definedBySameInstruction(llvm::ArrayRef<MedOp> Ops, size_t Index,
                                      const MedVar &V) {
  for (size_t J = Index; J-- > 0 && Ops[J].Addr == Ops[Index].Addr;)
    if (!V.isConst() && Ops[J].Output.Kind == V.Kind &&
        valueKey(Ops[J].Output) == valueKey(V))
      return &Ops[J];
  return nullptr;
}

bool isStackPointer(const MedVar &V) {
  return V.Kind == MedVar::Reg && V.RegOff == x86reg::RSP;
}

/// The stack pointer that the operation at \p Index moves, where it moves it by
/// a number of bytes.
std::optional<MedVar> movedStackPointer(llvm::ArrayRef<MedOp> Ops,
                                        size_t Index) {
  const MedOp *Op = &Ops[Index];
  if (!isStackPointer(Op->Output))
    return std::nullopt;
  while (Op && Op->NumInputs &&
         llvm::is_contained({NdOp::COPY, NdOp::INT_ZEXT, NdOp::SUBBYTES,
                             NdOp::INT_ADD, NdOp::INT_SUB},
                            Op->Opcode)) {
    if (isStackPointer(Op->Inputs[0]))
      return Op->Inputs[0];
    Op = definedBySameInstruction(Ops, Index, Op->Inputs[0]);
  }
  return std::nullopt;
}

/// Whether the store at \p Index is a push of one word.
bool isWordPush(llvm::ArrayRef<MedOp> Ops, size_t Index) {
  const MedOp &Op = Ops[Index];
  if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2 ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !isStackPointer(Op.Inputs[0]) || Op.Inputs[1].Size != WordBytes)
    return false;
  const MedOp *Lowered = definedBySameInstruction(Ops, Index, Op.Inputs[0]);
  return Lowered && Lowered->Opcode == NdOp::INT_SUB &&
         Lowered->NumInputs == 2 && Lowered->Inputs[1].isConst() &&
         Lowered->Inputs[1].ConstVal == WordBytes;
}

/// The words of a function's frame that no call can take as an argument.
class FrameWords {
public:
  FrameWords(const MedFunc &Func, EntryStackOffsetProof &Stack,
             const EntryValues &Entered)
      : Own(Func, getTargetRegInfo(Arch::X86),
            [&](const MedVar &V) { return Stack.offset(V); }) {
    for (const MedBlock &Block : Func.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const MedOp &Op = Block.Ops[I];
        if (const auto Before = movedStackPointer(Block.Ops, I)) {
          const auto From = Stack.offset(*Before);
          const auto To = Stack.offset(Op.Output);
          if (From && To && *To < *From) {
            ++Taken[*To];
            --Taken[*From];
          }
        }
        if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2 ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          continue;
        const auto At = Stack.offset(Op.Inputs[0]);
        if (!At)
          continue;
        const MedOp *Address =
            definedBySameInstruction(Block.Ops, I, Op.Inputs[0]);
        // What the function saves of its caller's, and what it stores by its
        // frame pointer: an argument goes where the stack pointer is.
        if ((isWordPush(Block.Ops, I) && Entered.holds(Op.Inputs[1]) &&
             getTargetRegInfo(Arch::X86).isCalleeSaveReg(
                 Op.Inputs[1].RegOff)) ||
            (Address && Address->NumInputs &&
             Address->Inputs[0].Kind == MedVar::Reg &&
             Address->Inputs[0].RegOff == x86reg::RBP))
          Kept.push_back(*At);
      }
    llvm::sort(Kept);
    int Depth = 0;
    for (auto &[Place, Change] : Taken)
      Change = Depth += Change;
  }

  /// Whether one word from \p First through \p Last is the function's own.
  /// Only a word taken from the stack once is the same one all along.
  bool anyIn(int64_t First, int64_t Last) const {
    // The registers a prologue saves lie right below what it made room for.
    for (int64_t Place = Last; Place >= First; Place -= WordBytes)
      if (takenOnce(Place) && isOwn(Place))
        return true;
    return false;
  }

private:
  bool takenOnce(int64_t Place) const {
    const auto It = Taken.upper_bound(Place);
    return It != Taken.begin() && std::prev(It)->second == 1;
  }
  bool isOwn(int64_t Place) const {
    const auto It = llvm::lower_bound(Kept, Place);
    return (It != Kept.end() && *It < Place + WordBytes) ||
           Own.anyIn(Place, WordBytes);
  }

  const OwnFramePlaces Own;
  std::vector<int64_t> Kept;
  /// How many instructions take the words from each place up to the next.
  std::map<int64_t, int> Taken;
};

/// Follows the word a push wrote on every way from it.
class PushedWord {
public:
  PushedWord(const MedFunc &Func, EntryStackOffsetProof &Stack,
             const FrameWords &Frame, int64_t Slot)
      : Func(Func), Stack(Stack), Frame(Frame), Slot(Slot) {
    for (size_t I = 0; I < Func.Blocks.size(); ++I)
      Places.try_emplace(Func.Blocks[I].Id, I);
  }

  /// Whether nothing reads what the push at \p Index of \p Block stored.
  bool onlyMakesRoom(size_t Block, size_t Index) {
    // The C++ runtime can read SavedESP without an explicit load in this
    // CFG. Only dropCxxStackReservation may discard a push into that cell.
    // The registration is relative to EBP, one saved word below entry ESP,
    // and SavedESP immediately precedes the registration.
    if (const auto &EH = Func.ExceptionMetadata;
        EH && EH->Encoding == ExceptionEncoding::X86CxxFuncInfo) {
      const auto &Chain = EH->Registration;
      if (!Chain || !Chain->RegistrationOffset || Chain->RealignedFrame ||
          bytesOf(int64_t(*Chain->RegistrationOffset) - 2 * WordBytes,
                  WordBytes))
        return false;
    }
    Arrived.assign(Func.Blocks.size(), std::nullopt);
    if (!follow(Block, Index + 1, {0, Slot}))
      return false;
    while (!Work.empty()) {
      const size_t Next = Work.pop_back_val();
      if (!follow(Next, 0, *Arrived[Next]))
        return false;
    }
    return true;
  }

private:
  static constexpr uint8_t AllBytes = (1u << WordBytes) - 1;

  /// What a way to one point left.
  struct State {
    /// The bytes of the word stored since, one bit each.
    uint8_t Stored = 0;
    /// The stack pointer.
    std::optional<int64_t> Top;
    bool operator==(const State &O) const {
      return Stored == O.Stored && Top == O.Top;
    }
  };

  /// The bytes of the word an access of \p Bytes at \p At touches.
  uint8_t bytesOf(int64_t At, unsigned Bytes) const {
    uint8_t Mask = 0;
    for (int64_t I = 0; I < WordBytes; ++I)
      if (Slot + I >= At && Slot + I < At + int64_t(Bytes))
        Mask |= 1u << I;
    return Mask;
  }

  /// Whether \p V points at the word or below it, from where an object can
  /// reach over it.
  bool reaches(const MedVar &V) const {
    if (V.isConst())
      return false;
    const auto At = Stack.offset(V);
    return At && *At < Slot + WordBytes;
  }

  bool handsOut(const MedOp &Op) const;
  bool popsUnused(const MedBlock &Block, size_t Index);
  bool isUnused(const MedVar &V);
  bool mayTake(const MedBlock &Block, size_t Index, const State &S) const;
  bool follow(size_t Id, size_t From, State S);
  void enter(size_t From, int Id, State S);

  const MedFunc &Func;
  EntryStackOffsetProof &Stack;
  const FrameWords &Frame;
  const int64_t Slot;
  llvm::DenseMap<int, size_t> Places;        // of the blocks, by number
  std::vector<std::optional<State>> Arrived; // by place
  llvm::SmallVector<size_t, 8> Work;
  /// The values something reads, and what each plain copy of one is.
  std::optional<ValueSet> Read;
  llvm::DenseMap<ValueKey, llvm::SmallVector<ValueKey, 2>> Copies;
};

/// Whether \p Op gives something else an address the word can be reached by.
/// The function never stored to the word then, so whoever receives the address
/// fills it.
bool PushedWord::handsOut(const MedOp &Op) const {
  for (uint8_t I = 0; I < Op.NumInputs; ++I) {
    if (!reaches(Op.Inputs[I]))
      continue;
    const StackAddressUse Use = stackAddressUse(Op, I);
    if (Use == StackAddressUse::Release ||
        (Use == StackAddressUse::Derive && !isStackPointer(Op.Output) &&
         !Stack.offset(Op.Output)))
      return true;
  }
  return false;
}

/// Whether nothing reads \p V, directly or by a copy.
bool PushedWord::isUnused(const MedVar &V) {
  if (!Read) {
    Read.emplace();
    const auto Use = [&](const MedVar &Used) {
      if (!Used.isConst())
        Read->insert(valueKey(Used));
    };
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        for (const auto &[Pred, Arg] : Phi.Args) {
          (void)Pred;
          Use(Arg);
        }
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            !Op.Inputs[0].isConst())
          Copies[valueKey(Op.Inputs[0])].push_back(valueKey(Op.Output));
        else
          for (uint8_t I = 0; I < Op.NumInputs; ++I)
            Use(Op.Inputs[I]);
    }
  }
  llvm::SmallVector<ValueKey, 4> Pending{valueKey(V)};
  ValueSet Seen;
  while (!Pending.empty()) {
    const ValueKey Key = Pending.pop_back_val();
    if (!Seen.insert(Key).second)
      continue;
    if (Read->contains(Key))
      return false;
    if (const auto It = Copies.find(Key); It != Copies.end())
      Pending.append(It->second.begin(), It->second.end());
  }
  return true;
}

/// Whether the load at \p Index is that of a pop which only frees the word.
bool PushedWord::popsUnused(const MedBlock &Block, size_t Index) {
  const MedOp &Load = Block.Ops[Index];
  if (Load.Opcode != NdOp::LOAD || !isStackPointer(Load.Inputs[0]))
    return false;
  for (size_t I = Index + 1;
       I < Block.Ops.size() && Block.Ops[I].Addr == Load.Addr; ++I)
    if (isStackPointer(Block.Ops[I].Output))
      return isUnused(Load.Output);
  return false;
}

/// Whether the call at \p Index can take the word as an argument.  Its
/// arguments are the words from the stack pointer up, without a gap.
bool PushedWord::mayTake(const MedBlock &Block, size_t Index,
                         const State &S) const {
  if (Frame.anyIn(S.Top.value_or(Slot), Slot))
    return false;
  if (!S.Top)
    return true;
  const MedOp &Call = Block.Ops[Index];
  std::optional<int64_t> Bytes;
  if (Call.CalleeStackArgs >= 0 && Call.CalleeVariadicFrom < 0)
    Bytes = Call.CalleeStackArgs * WordBytes;
  // What the callee frees it was passed.
  for (size_t I = Index + 1;
       I < Block.Ops.size() && Block.Ops[I].Addr == Call.Addr; ++I)
    if (isStackPointer(Block.Ops[I].Output))
      if (const auto After = Stack.offset(Block.Ops[I].Output))
        Bytes = std::max(Bytes.value_or(0), *After - *S.Top);
  return !Bytes || Slot < *S.Top + *Bytes;
}

/// Goes on from the operation at \p From of block \p Id.  False where
/// something may read what the push stored.
bool PushedWord::follow(size_t Id, size_t From, State S) {
  const MedBlock &Block = Func.Blocks[Id];
  // An exception can leave the block before any of its stores.
  for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs)
    enter(Id, Edge.BlockId, {S.Stored, std::nullopt});
  for (size_t I = From; I < Block.Ops.size(); ++I) {
    const MedOp &Op = Block.Ops[I];
    if (Op.Dead)
      continue;
    if (const auto Load = stackMemoryRead(Op))
      if (const auto At = Stack.offset(Op.Inputs[Load->AddressInput]))
        if ((bytesOf(*At, Load->Bytes) & ~S.Stored) && !popsUnused(Block, I))
          return false;
    switch (Op.Opcode) {
    case NdOp::ATOMIC_XCHG:
    case NdOp::ATOMIC_ADD:
    case NdOp::ATOMIC_CMPXCHG:
      if (Op.NumInputs)
        if (const auto At = Stack.offset(Op.Inputs[0]))
          if (bytesOf(*At, Op.Output.Size) & ~S.Stored)
            return false;
      break;
    case NdOp::STORE:
      if (Op.NumInputs >= 2 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (const auto At = Stack.offset(Op.Inputs[0]))
          S.Stored |= bytesOf(*At, Op.Inputs[1].Size);
      break;
    default:
      break;
    }
    if (handsOut(Op) || S.Stored == AllBytes || Op.Opcode == NdOp::RETURN)
      return true;
    if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
        mayTake(Block, I, S))
      return false;
    if (isStackPointer(Op.Output))
      S.Top = Stack.offset(Op.Output);
    if (S.Top && *S.Top > Slot)
      return true; // freed
    // Nobody knows what a jump through a pointer reads.
    if (Op.Opcode == NdOp::INDIR_BR && Block.Succs.empty())
      return false;
  }
  for (const int Succ : Block.Succs)
    enter(Id, Succ, S);
  return true;
}

/// Arrives at the block numbered \p Id from block \p From.
void PushedWord::enter(size_t From, int Id, State S) {
  const auto Block = Places.find(Id);
  if (Block == Places.end())
    return;
  const size_t To = Block->second;
  for (const PhiNode &Phi : Func.Blocks[To].Phis) {
    if (isStackPointer(Phi.Output)) {
      S.Top = Stack.offset(Phi.Output);
      continue;
    }
    if (Stack.offset(Phi.Output))
      continue;
    for (const auto &[Pred, Arg] : Phi.Args)
      if (Pred == Func.Blocks[From].Id && reaches(Arg))
        return; // handed out
  }
  std::optional<State> &Known = Arrived[To];
  if (Known) {
    const State Joined{uint8_t(Known->Stored & S.Stored),
                       Known->Top == S.Top ? S.Top : std::nullopt};
    if (Joined == *Known)
      return;
    Known = Joined;
  } else {
    Known = S;
  }
  Work.push_back(To);
}

/// Whether anything but \p Copy reads the value \p LiveIn.
bool isReadElsewhere(const MedFunc &Func, const MedVar &LiveIn,
                     const MedOp &Copy) {
  const auto Same = [&](const MedVar &V) {
    return !V.isConst() && valueKey(V) == valueKey(LiveIn);
  };
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args) {
        (void)Pred;
        if (Same(Arg))
          return true;
      }
    for (const MedOp &Op : Block.Ops) {
      if (&Op == &Copy)
        continue;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Same(Op.Inputs[I]))
          return true;
    }
  }
  return false;
}

/// The direct MSVC C++ frame reserves its SavedESP cell with PUSH ECX.
/// The source continuation analysis has proved the stack the runtime
/// resumes on. Check the two straight-line installation orders separately:
/// neither exposes the reserved value to a call, an active try, or a read.
/// A signature query needs only this prefix, never a reconstructed catch
/// continuation. Neither projection changes the physical function.
bool dropCxxStackReservation(MedFunc &Func, const BinaryImage &Image,
                             bool ForCallSignature) {
  const bool SignatureOnly =
      ForCallSignature && !Func.AnalysisOnly && Func.CompleteLiftCoverage;
  if ((!Func.AnalysisOnly && !SignatureOnly) || Func.SkippedSSA ||
      Func.AnalystStackFrame || Image.functionHasBytePatch(Func.Entry) ||
      Func.EntryKind != StackEntryKind::Call || !Func.RegistrationStates ||
      !Func.ExceptionMetadata || Image.Arch != Arch::X86 ||
      Image.abiFormat() != BinaryFormat::COFF)
    return false;
  const auto &EH = *Func.ExceptionMetadata;
  if (EH.Encoding != ExceptionEncoding::X86CxxFuncInfo ||
      EH.ParseStatus != ExceptionParseStatus::Complete || !EH.Cxx ||
      !EH.Cxx->hasValidStateGraph() || !EH.Registration ||
      EH.CodeRange.Begin != Func.Entry || Func.Entry > UINT32_MAX ||
      (EH.Personality != ExceptionPersonality::CxxFrameHandler3 &&
       EH.Personality != ExceptionPersonality::CxxFrameHandlerX86) ||
      EH.Registration->cxxRuntimeFrameOffset() != 0 ||
      EH.Registration->RealignedFrame)
    return false;
  const auto &Chain = *EH.Registration;
  auto &Entry = Func.Blocks.front();
  if (Entry.StartAddr != Func.Entry || !Entry.Preds.empty() ||
      !Entry.ExceptionalPreds.empty() || !Entry.Phis.empty() ||
      Entry.Succs.size() != 1 ||
      size_t(Entry.Succs.front()) >= Func.Blocks.size())
    return false;
  auto &Body = Func.Blocks[Entry.Succs.front()];
  if (Body.Preds.size() != 1 || Body.Preds.front() != Entry.Id ||
      !Body.ExceptionalPreds.empty() || !Body.Phis.empty() ||
      Body.StartAddr != Entry.EndAddr)
    return false;

  va_t At = Func.Entry;
  auto Take = [&](std::initializer_list<uint8_t> Expected) {
    const auto *Bytes = Image.readVA(At, Expected.size());
    if (!Bytes || !std::equal(Expected.begin(), Expected.end(), Bytes))
      return false;
    At += Expected.size();
    return true;
  };
  // PUSH EBP; MOV EBP,ESP; PUSH -1; PUSH handler; PUSH FS:[0] via EAX.
  if (!Take({0x55, 0x8b, 0xec, 0x6a, 0xff, 0x68}))
    return false;
  const auto *Handler = Image.readVA(At, sizeof(uint32_t));
  if (!Handler || llvm::support::endian::read32le(Handler) != Chain.HandlerVA)
    return false;
  At += sizeof(uint32_t);
  if (!Take({0x64, 0xa1, 0, 0, 0, 0, 0x50}))
    return false;
  const bool InstallFirst = Chain.ChainInstallVA == At;
  if (InstallFirst &&
      (!Take({0x64, 0x89, 0x25, 0, 0, 0, 0}) || Body.StartAddr != At))
    return false;
  const va_t Push = At;
  if (!Take({0x51, 0x83, 0xec}))
    return false;
  const auto *Allocation = Image.readVA(At++, 1);
  if (!Allocation || int8_t(*Allocation) < int(sizeof(uint32_t)))
    return false;
  // Some GS frames place an extra copy of the cookie in a local
  // before saving EBX, ESI and EDI. All three registers follow the
  // allocation immediately in the other two layouts.
  const bool SavedFirst = Take({0x53, 0x56, 0x57});
  if (!InstallFirst) {
    // The one load between the reservation and its overwrite must
    // address the image, never the pending stack cell.
    if (!Take({0xa1}))
      return false;
    const auto *Cookie = Image.readVA(At, sizeof(uint32_t));
    if (!Cookie || !Image.readVA(llvm::support::endian::read32le(Cookie),
                                 sizeof(uint32_t)))
      return false;
    At += sizeof(uint32_t);
    if (!Take({0x33, 0xc5}) || (!SavedFirst && !Take({0x89, 0x45, 0xec})))
      return false;
  }
  if (!SavedFirst && (InstallFirst || !Take({0x53, 0x56, 0x57})))
    return false;
  if (!InstallFirst &&
      (!Take({0x50, 0x8d, 0x45, 0xf4}) || Chain.ChainInstallVA != At ||
       !Take({0x64, 0xa3, 0, 0, 0, 0}) || Body.StartAddr != At))
    return false;
  const va_t Save = At;
  if (!Take({0x89, 0x65, 0xf0}) || At > Body.EndAddr || At > EH.CodeRange.End)
    return false;
  constexpr int32_t Word = sizeof(uint32_t);
  const int32_t Slot = *Chain.RegistrationOffset - Word;
  const int32_t Saved = Slot - *Allocation - (InstallFirst ? 3 : 4) * Word;
  // Nested catch returns restore their own stack. For a displayed body
  // require an independent parent continuation and agreement on each return.
  bool Parent = false;
  for (const auto &C : Func.RegistrationStates->AnalysisCxxContinuations) {
    if (C.SavedCallbackVA)
      continue;
    if (C.SavedStackOffset != Saved)
      return false;
    Parent = true;
  }
  if (!Parent && !SignatureOnly)
    return false;
  // The two stores must still agree in SSA. Offsets from the entry stack
  // pointer include the word that saved EBP before establishing the frame.
  EntryStackOffsetProof Stack(Func, Arch::X86, Image.abiFormat(),
                              Func.EntryKind);
  auto &Ops = (InstallFirst ? Body : Entry).Ops;
  auto It = llvm::find_if(Ops, [&](const auto &Op) {
    return Op.Addr == Push && Op.Opcode == NdOp::STORE;
  });
  auto Store = llvm::find_if(Body.Ops, [&](const auto &Op) {
    return Op.Addr == Save && Op.Opcode == NdOp::STORE;
  });
  const auto AtSlot = [&](const MedOp &Op) {
    return !Op.Dead && Op.NumInputs == 2 && Op.Inputs[1].Size == Word &&
           Op.MemoryOrdering == NdMemoryOrdering::None &&
           Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Stack.offset(Op.Inputs[0]) == Slot - Word;
  };
  if (It == Ops.end() || Store == Body.Ops.end() || !AtSlot(*It) ||
      !AtSlot(*Store) || It->Inputs[1].Kind != MedVar::Reg ||
      It->Inputs[0].Kind != MedVar::Reg ||
      It->Inputs[0].RegOff != x86reg::RSP ||
      It->Inputs[1].RegOff != x86reg::RCX || It->Inputs[1].SSAVer != 0 ||
      Store->Inputs[1].Kind != MedVar::Reg ||
      Store->Inputs[1].RegOff != x86reg::RSP ||
      Stack.offset(Store->Inputs[1]) != Saved - Word)
    return false;
  Ops.erase(It);
  return true;
}

} // namespace

void dropReservingPushes(MedFunc &Func, const BinaryImage *Image,
                         bool ForCallSignature) {
  if (Func.Blocks.empty() || Func.SkippedSSA)
    return;
  llvm::SmallVector<uint64_t, 2> Registers;
  if (Image && dropCxxStackReservation(Func, *Image, ForCallSignature))
    Registers.push_back(x86reg::RCX);
  std::optional<EntryValues> Entered;                     // once a push asks
  llvm::SmallVector<std::pair<size_t, size_t>, 4> Pushes; // block, operation
  for (size_t B = 0; B < Func.Blocks.size(); ++B)
    for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I) {
      if (!isWordPush(Func.Blocks[B].Ops, I))
        continue;
      const MedVar &Value = Func.Blocks[B].Ops[I].Inputs[1];
      if (Value.Kind != MedVar::Reg ||
          !llvm::is_contained({x86reg::RAX, x86reg::RCX, x86reg::RDX},
                              Value.RegOff))
        continue;
      if (!Entered)
        Entered.emplace(Func);
      if (Entered->holds(Value))
        Pushes.push_back({B, I});
    }
  if (!Pushes.empty()) {
    EntryStackOffsetProof Stack(
        Func, Arch::X86, Image ? Image->abiFormat() : BinaryFormat::Unknown,
        Func.EntryKind);
    const FrameWords Frame(Func, Stack, *Entered);
    llvm::erase_if(Pushes, [&](const auto &Push) {
      const auto Slot =
          Stack.offset(Func.Blocks[Push.first].Ops[Push.second].Inputs[0]);
      return !Slot || !PushedWord(Func, Stack, Frame, *Slot)
                           .onlyMakesRoom(Push.first, Push.second);
    });
    for (const auto &[B, I] : llvm::reverse(Pushes)) {
      auto &Ops = Func.Blocks[B].Ops;
      Registers.push_back(Ops[I].Inputs[1].RegOff);
      Ops.erase(Ops.begin() + static_cast<ptrdiff_t>(I));
    }
  }
  // The register is no parameter when nothing else reads what it came in with.
  auto &Entry = Func.Blocks.front().Ops;
  for (const uint64_t Register : Registers) {
    const auto Copy = llvm::find_if(Entry, [&](const MedOp &Op) {
      return isEntryLiveInCopy(Op, Register);
    });
    if (Copy == Entry.end() || isReadElsewhere(Func, Copy->Output, *Copy) ||
        isReadElsewhere(Func, Copy->Inputs[0], *Copy))
      continue;
    Entry.erase(Copy);
  }
}

} // namespace med_calling_conv_detail

} // namespace neverd
