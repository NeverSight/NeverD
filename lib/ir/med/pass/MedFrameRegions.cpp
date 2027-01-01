//===- MedFrameRegions.cpp - Frame bytes that hold objects ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedFrameRegions.h"

#include "../X86/X64FrameLayout.h"
#include "../abi/MedABIPassDetail.h"
#include "MedFrameBorrow.h"
#include "MedStackRecurrence.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/FrameAddressWalk.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedDCE.h"
#include "neverd/ir/med/MedDominatedSelects.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedProvenStackOffsets.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/MedStackGuard.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Sequence.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

namespace neverd {
namespace {

using ValueSet = llvm::DenseSet<MedValueKey, MedValueKeyInfo>;

/// A run of bytes the function touches: an access, or the first byte of an
/// address it hands on. A known transfer contributes both.
struct Touch {
  int64_t Begin;
  int64_t End;
  bool Address;
  /// Only a complete callee proof rules out a use below the address.
  bool Forward = false;

  auto operator<=>(const Touch &) const = default;
};

/// What an operation does to the memory one of its inputs points to.
struct MemoryUpdate {
  uint64_t Bytes;
  /// Whether it leaves the bytes as they are.
  bool Keeps;
};

/// The locked update \p Op makes through its input \p Input, of a size the
/// operation states.
std::optional<MemoryUpdate> lockedUpdate(const MedOp &Op, unsigned Input) {
  switch (Op.Opcode) {
  case NdOp::ATOMIC_XCHG:
  case NdOp::ATOMIC_ADD:
  case NdOp::ATOMIC_CMPXCHG:
    if (Input)
      return std::nullopt;
    return MemoryUpdate{std::max(Op.Output.Size, Op.Inputs[1].Size),
                        Op.Opcode == NdOp::ATOMIC_ADD &&
                            Op.Inputs[1].isConst() && !Op.Inputs[1].ConstVal};
  case NdOp::INTRINSIC: {
    if (Input != 1 || Op.NumInputs != 3 || !Op.Inputs[0].isConst())
      return std::nullopt;
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
    const auto Contract = x86SystemStateContract(Id);
    const MedVar &Value = Op.Inputs[2];
    if (Contract.Kind != X86SystemStateKind::LockedLogic ||
        Contract.MemoryArgument != 0 || !Value.Size || Value.Size > 8)
      return std::nullopt;
    const uint64_t Ones = llvm::maskTrailingOnes<uint64_t>(Value.Size * 8);
    return MemoryUpdate{Value.Size,
                        Value.isConst() &&
                            (Value.ConstVal & Ones) ==
                                (Id == Intrinsic::X86LockedAnd ? Ones : 0)};
  }
  default:
    return std::nullopt;
  }
}

/// Whether \p Op does nothing but check the alignment of its first operand, as
/// an instruction that moves an aligned vector does.
bool checksAlignment(const MedOp &Op) {
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 3 &&
         Op.Inputs[0].isConst() &&
         Op.Inputs[0].ConstVal ==
             static_cast<uint64_t>(Intrinsic::RequireAligned) &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Op.Inputs[2].isConst() && llvm::isPowerOf2_64(Op.Inputs[2].ConstVal);
}

/// Whether \p Op puts more than a fixed distance between an address and the
/// number it makes of it.
bool mixesAddress(NdOp Op) {
  switch (Op) {
  case NdOp::INT_XOR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_MULT:
  case NdOp::INT_DIV:
  case NdOp::INT_REM:
    return true;
  default:
    return false;
  }
}

/// Whether the constant \p Mask keeps the lowest bits of an address. Those the
/// stack's alignment decides are the same wherever an object lies.
bool isLowMask(const MedVar &Mask) {
  return Mask.isConst() && Mask.Size &&
         !(Mask.ConstVal >> (std::min<unsigned>(Mask.Size, 8) * 8 - 1) & 1);
}
bool keepsPlace(const MedVar &Mask) {
  return isLowMask(Mask) && Mask.ConstVal >= kSyntheticStackAlignment;
}

/// Whether \p Op tells two values apart.
bool comparesValues(NdOp Op) {
  switch (Op) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
    return true;
  default:
    return false;
  }
}

/// \p Ranges in order, with those that touch joined.
static std::vector<FrameRegion> joined(std::vector<FrameRegion> Ranges) {
  llvm::sort(Ranges, [](const FrameRegion &A, const FrameRegion &B) {
    return std::tie(A.Begin, A.End) < std::tie(B.Begin, B.End);
  });
  std::vector<FrameRegion> Runs;
  for (const FrameRegion &R : Ranges)
    if (!Runs.empty() && R.Begin <= Runs.back().End)
      Runs.back().End = std::max(Runs.back().End, R.End);
    else
      Runs.push_back(R);
  return Runs;
}

class RegionFinder {
public:
  RegionFinder(MedFunc &Func, llvm::ArrayRef<LowBlock> Original,
               const BinaryImage &Image,
               const std::optional<FrameByteRuns> &HandlerReads,
               llvm::ArrayRef<FrameBorrow> Borrows,
               const std::set<va_t> &UserPrototypes)
      : Func(Func), Original(Original), Image(Image),
        HandlerReads(HandlerReads), Borrows(Borrows),
        UserPrototypes(UserPrototypes), TRI(getTargetRegInfo(Image.Arch)),
        Format(Image.abiFormat()),
        Layout(Image.ExceptionMetadata.GoModule
                   ? integerArgumentLayoutOf(Func, TRI)
                   : TRI.integerArgumentLayout(Format)),
        Entry(Func, Image.Arch, Format, Func.EntryKind) {}

  FrameRegions settle();

private:
  struct Use {
    const MedOp *Op;
    unsigned Input;
  };

  void index();
  bool derives();
  bool propagate(ValueSet &Addresses, std::vector<MedValueKey> &Work);
  bool simplifyAddresses();
  std::optional<int64_t> at(const MedVar &V) {
    if (V.isConst())
      return std::nullopt;
    if (Aligned.empty())
      return Entry.offset(V);
    const auto It = Aligned.find(medValueKey(V));
    return It == Aligned.end() ? std::nullopt
                               : std::optional<int64_t>(It->second);
  }
  bool derived(const MedVar &V) const {
    return !V.isConst() && V.Id >= 0 && Derived.contains(medValueKey(V));
  }
  void observe();
  /// Whether nothing the views print reads \p V: a register's saved value is
  /// only put back for the caller.
  bool idle(const MedVar &V) const {
    return !V.isConst() && !Observed.contains(medValueKey(V));
  }
  bool keptForCaller(const MedVar &V) const;
  bool pushes(const MedOp &Store) const;
  bool collectReserved();
  void settleRealignedArguments();
  bool madeByMicrosoft() const;
  bool collectTouches();
  FrameBorrow borrow(size_t Index) const {
    return Borrows.empty() ? FrameBorrow::None : Borrows[Index];
  }
  unsigned transferPointers(const MedCallInfo &Call) const;
  unsigned transferPointers(const MedOp &Site, const MedCallInfo *Call) const;
  void handArgument(const MedVar &Arg, FrameBorrow Use, const MedVar *Count);
  void collectUse(const MedOp &Op, unsigned Input);
  bool collectIndexedAccesses();
  void follow(const MedVar &V, int64_t Source);
  bool addressesByNumber();
  bool callsTell(const MedBlock &Block, size_t Index, int64_t Disp,
                 uint64_t Bytes);
  struct ArgumentWord;
  void collectArgumentWords();
  bool findPassedValue(ArgumentWord &Load);
  bool calleesTake(int64_t Begin, int64_t End) const;
  std::vector<FrameRegion> settleArgumentWords();
  bool isGuard(const MedVar &V) const;
  bool readsGuard(const MedOp &Mix, unsigned Address);
  void collectGuards();
  void joinUnnamedArguments();
  void touch(int64_t Begin, uint64_t Bytes) {
    Touches.push_back(
        {Begin, Begin + int64_t(std::max<uint64_t>(Bytes, 1)), false});
  }
  void hand(int64_t Disp, bool Forward = false, uint64_t Bytes = 0) {
    Touches.push_back({Disp, Disp + 1, true, Forward});
    if (Bytes) {
      touch(Disp, Bytes);
      HasTransfer = true;
    } else
      OpenAddress = true;
  }
  /// The first displacement from \p Disp on that the ABI aligns the stack to.
  int64_t stackAligned(int64_t Disp) const {
    constexpr auto Alignment = static_cast<int64_t>(kSyntheticStackAlignment);
    const auto Residue = static_cast<int64_t>(
        syntheticEntryStackResidue(Image.Arch, Format, Func.EntryKind));
    return Disp + (-(Disp + Residue) & (Alignment - 1));
  }
  /// Whether the caller gives every register argument a slot of its own above
  /// the return address, as on 64-bit Windows.
  bool hasHomeSlots() const {
    return Image.Arch == Arch::X64 && Format == BinaryFormat::COFF &&
           !Image.ExceptionMetadata.GoModule;
  }
  bool touches(int64_t Begin, int64_t End) const {
    return llvm::any_of(Touches, [&](const Touch &T) {
      return T.Begin < End && Begin < T.End;
    });
  }

  bool pointsOutside() const;
  std::vector<FrameRegion> partition();
  std::vector<FrameRegion> takeGuardWords();
  std::vector<FrameRegion> clearRuns(std::vector<FrameRegion> Words) const;
  std::vector<FrameRegion> separators() const;
  void splitAtEntry(std::vector<FrameRegion> &Regions) const;
  void splitArgumentSlots(std::vector<FrameRegion> &Regions) const;
  void keepFences(std::vector<FrameRegion> &Regions) const;
  void joinAtEnds(std::vector<FrameRegion> &Regions) const;
  void limitTransferTails(std::vector<FrameRegion> &Regions) const;

  MedFunc &Func;
  llvm::ArrayRef<LowBlock> Original;
  const BinaryImage &Image;
  const std::optional<FrameByteRuns> &HandlerReads;
  llvm::ArrayRef<FrameBorrow> Borrows;
  const std::set<va_t> &UserPrototypes;
  const TargetRegInfo &TRI;
  BinaryFormat Format;
  IntegerArgumentLayout Layout;
  EntryStackOffsetProof Entry;
  MedValueMap<int64_t> Aligned;
  size_t Budget = limits::ir::kFrameRegionWork;

  MedValueMap<llvm::SmallVector<Use, 2>> Uses;
  MedValueMap<llvm::SmallVector<const PhiNode *, 1>> Joins;
  ValueSet Arguments;
  /// The operation that makes a value, and every value something makes: a
  /// join, a call or an operation of several results has no single one.
  MedValueMap<const MedOp *> Definitions;
  ValueSet Defined;
  ValueSet Observed;
  ValueSet Derived;
  std::map<std::pair<int, int>, size_t> Calls;
  std::map<int, size_t> BlockIndex;
  /// Each call's stack pointer and the bytes it passes from there, its
  /// callee's home slots with them.
  struct Outgoing {
    int64_t Stack;
    int64_t Home;
    int64_t End;
    /// Whether that is all the callee takes.
    bool Counted = false;
    /// A second argument can reach back into the same area.
    bool Borrowed = false;
  };
  std::map<const MedOp *, Outgoing> Passed;
  /// How far the bytes reach, by stack pointer, that callees are known to
  /// take from there (MedCallInfo::StackArgumentsCounted).
  std::map<int64_t, int64_t> Counted;
  /// The bytes that hold no object: the return address, saved registers and
  /// the guard's words.
  std::vector<FrameRegion> Reserved;
  /// Those callees are known to take, or a push took for them.
  std::vector<FrameRegion> Areas;
  std::vector<Touch> Touches;
  /// Some address passes on without a proved extent, even if another
  /// appearance of the same SSA value has one.
  bool OpenAddress = false;
  bool HasTransfer = false;
  /// The addresses that may be read as numbers by another function.
  llvm::SmallVector<int64_t, 4> LowBits;
  bool MovingLowBits = false;
  /// Memory operations with a moving address, not merely the address a
  /// calculation starts with. Their widths belong to those operations.
  llvm::SmallVector<MedVar, 4> Moving;
  llvm::SmallVector<uint64_t, 4> Widths;
  /// An index or a cursor advancing around a loop, not a choice between
  /// two fixed addresses. Only the former can fill the interval between
  /// its extreme displacements.
  std::vector<MedValueKey> IndexRoots;
  std::vector<MedValueKey> Differences;
  /// A store of an argument where its call finds it, or the read that stands
  /// for the callee's.
  struct ArgumentWord {
    MedOp *Op;
    const MedBlock *Block;
    size_t Index;
    int64_t Begin;
    int64_t End;
    /// What a read finds, from which of its bytes.
    std::optional<MedVar> Value = {};
    int64_t From = 0;
  };
  std::vector<ArgumentWord> ArgumentWords;
  llvm::DenseSet<const MedOp *> Travels;
  /// The words that hold the stack guard.
  std::set<int64_t> Guards;
  /// The words a fence locks. It leaves what they hold and reads none of it,
  /// so any bytes serve.
  std::vector<FrameRegion> Fences;
  /// The slots above the entry stack pointer that are stored to, and read.
  std::set<int64_t> StoredHomes;
  std::set<int64_t> ReadHomes;
  /// Addresses compared with values that nothing here follows.
  std::set<int64_t> Compared;
  int64_t LowestStack = 0;
  bool Indexed = false;
  bool ByNumber = false;
};

void RegionFinder::index() {
  Uses.clear();
  Joins.clear();
  Arguments.clear();
  Definitions.clear();
  Defined.clear();
  Calls.clear();
  BlockIndex.clear();
  const auto Define = [&](const MedVar &V) {
    if (V.Id >= 0 && V.Size && !V.isConst())
      Defined.insert(medValueKey(V));
  };
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    Define(Clobber.Value);
  for (size_t B = 0; B < Func.Blocks.size(); ++B) {
    const MedBlock &Block = Func.Blocks[B];
    BlockIndex.emplace(Block.Id, B);
    for (const PhiNode &Phi : Block.Phis) {
      Define(Phi.Output);
      for (const auto &Arm : Phi.Args)
        if (!Arm.second.isConst() && Arm.second.Id >= 0)
          Joins[medValueKey(Arm.second)].push_back(&Phi);
      if (Phi.ExceptionalEntry && !Phi.ExceptionalEntry->isConst() &&
          Phi.ExceptionalEntry->Id >= 0)
        Joins[medValueKey(*Phi.ExceptionalEntry)].push_back(&Phi);
    }
    for (const MedOp &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      if (Op.Output.Id >= 0 && Op.Output.Size && !Op.Output.isConst())
        Definitions.try_emplace(medValueKey(Op.Output), &Op);
      Define(Op.Output);
      llvm::for_each(Op.IntrinsicOutputs, Define);
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (!Op.Inputs[I].isConst() && Op.Inputs[I].Id >= 0)
          Uses[medValueKey(Op.Inputs[I])].push_back({&Op, I});
    }
  }
  for (const auto &[Index, Call] : llvm::enumerate(Func.CallInfos)) {
    Calls.emplace(std::pair{Call.BlockId, Call.OpIdx}, Index);
    for (const MedVar &Arg : Call.Args)
      if (!Arg.isConst() && Arg.Id >= 0)
        Arguments.insert(medValueKey(Arg));
  }
}

/// The values computed from the stack pointer as an address is: an offset, a
/// copy, a mask or the arm of a choice.
bool RegionFinder::derives() {
  Derived.clear();
  std::vector<MedValueKey> Work;
  const auto Add = [&](const MedVar &V) {
    if (!V.isConst() && V.Id >= 0 && Derived.insert(medValueKey(V)).second)
      Work.push_back(medValueKey(V));
  };
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis) {
      if (Phi.Output.Kind == MedVar::Reg &&
          TRI.isStackPointer(Phi.Output.RegOff))
        Add(Phi.Output);
      for (const auto &Arm : Phi.Args)
        if (Arm.second.Kind == MedVar::Reg &&
            TRI.isStackPointer(Arm.second.RegOff))
          Add(Arm.second);
    }
    for (const MedOp &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      if (Op.Output.Kind == MedVar::Reg && Op.Output.Id >= 0 &&
          Op.Output.Size && TRI.isStackPointer(Op.Output.RegOff))
        Add(Op.Output);
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I].Kind == MedVar::Reg &&
            TRI.isStackPointer(Op.Inputs[I].RegOff))
          Add(Op.Inputs[I]);
    }
  }
  return propagate(Derived, Work);
}

/// The same transport edges carry a frame address and a displacement
/// made from one. Track the latter only where it feeds a moving access.
bool RegionFinder::propagate(ValueSet &Addresses,
                             std::vector<MedValueKey> &Work) {
  const auto Add = [&](const MedVar &V) {
    if (!V.isConst() && V.Id >= 0 && Addresses.insert(medValueKey(V)).second)
      Work.push_back(medValueKey(V));
  };
  while (!Work.empty()) {
    if (!Budget)
      return false;
    --Budget;
    const MedValueKey Key = Work.back();
    Work.pop_back();
    if (const auto At = Joins.find(Key); At != Joins.end())
      for (const PhiNode *Phi : At->second)
        Add(Phi->Output);
    const auto At = Uses.find(Key);
    if (At == Uses.end())
      continue;
    for (const Use &U : At->second)
      switch (U.Op->Opcode) {
      case NdOp::COPY:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_AND:
      case NdOp::INT_OR:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
        Add(U.Op->Output);
        break;
      case NdOp::SUBBYTES:
        if (U.Input == 0)
          Add(U.Op->Output);
        break;
      case NdOp::SELECT:
        if (U.Input)
          Add(U.Op->Output);
        break;
      default:
        break;
      }
  }
  return true;
}

/// Moves the constant of an indexed frame address to its base. x86 adds the
/// index first: `[rsp + i * 4 + 20h]` names the stack pointer, and not the
/// array 20h bytes above it, for the address the index starts at. An address
/// tested against itself is that address. The alignment the ABI gives the
/// stack answers a check of an address in the frame, and nothing reads the
/// address there. Returns whether an operation changed.
bool RegionFinder::simplifyAddresses() {
  const auto StepOf = [](const MedOp &Op) -> std::optional<uint64_t> {
    if (Op.NumInputs != 2)
      return std::nullopt;
    if (Op.Opcode == NdOp::INT_ADD)
      for (unsigned I = 0; I < 2; ++I)
        if (Op.Inputs[I].isConst() && !Op.Inputs[1 - I].isConst())
          return Op.Inputs[I].ConstVal;
    if (Op.Opcode == NdOp::INT_SUB && Op.Inputs[1].isConst() &&
        !Op.Inputs[0].isConst())
      return uint64_t{0} - Op.Inputs[1].ConstVal;
    return std::nullopt;
  };
  std::optional<EntryStackOffsetProof> Before;
  const auto At = [&](const MedVar &V) {
    if (!Before)
      Before.emplace(Func, Image.Arch, Format, Func.EntryKind);
    return Before->offset(V);
  };
  const uint64_t Alignment =
      guaranteedEntryStackAlignment(Image.Arch, Format, Func.EntryKind);
  const uint64_t Residue =
      syntheticEntryStackResidue(Image.Arch, Format, Func.EntryKind);
  bool Changed = false;
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops)
      if (!Op.Dead && checksAlignment(Op) && derived(Op.Inputs[1]) &&
          Op.Inputs[2].ConstVal <= Alignment)
        if (const auto Disp = At(Op.Inputs[1]);
            Disp && !((Residue + static_cast<uint64_t>(*Disp)) &
                      (Op.Inputs[2].ConstVal - 1))) {
          Op.Dead = true;
          Changed = true;
        }
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Op : Block.Ops)
      if (!Op.Dead && Op.NumInputs == 2 &&
          (Op.Opcode == NdOp::INT_AND || Op.Opcode == NdOp::INT_OR) &&
          derived(Op.Inputs[0]) && !Op.Inputs[1].isConst() &&
          medValueKey(Op.Inputs[0]) == medValueKey(Op.Inputs[1]) &&
          Op.Inputs[0].Size == Op.Inputs[1].Size &&
          Op.Output.Size == Op.Inputs[0].Size) {
        Op.Opcode = NdOp::COPY;
        Op.NumInputs = 1;
        Changed = true;
      }
  for (MedBlock &Block : Func.Blocks)
    for (MedOp &Sum : Block.Ops) {
      if (Sum.Dead || Sum.Opcode != NdOp::INT_ADD || Sum.NumInputs != 2 ||
          Sum.Output.Size != TRI.PointerSize ||
          derived(Sum.Inputs[0]) == derived(Sum.Inputs[1]) ||
          Sum.Inputs[0].isConst() || Sum.Inputs[1].isConst())
        continue;
      const MedValueKey Key = medValueKey(Sum.Output);
      const auto Users = Uses.find(Key);
      if (Users == Uses.end() || Joins.contains(Key) || Arguments.contains(Key))
        continue;
      const auto Step = StepOf(*Users->second.front().Op);
      if (!Step || llvm::any_of(Users->second, [&](const Use &U) {
            return StepOf(*U.Op) != Step ||
                   U.Op->Output.Size != Sum.Output.Size;
          }))
        continue;
      const unsigned Index = derived(Sum.Inputs[0]) ? 1 : 0;
      if (!At(Sum.Inputs[1 - Index]))
        continue;
      const MedVar Moves = Sum.Inputs[Index];
      Sum.Inputs[Index] = MedVar::makeConst(*Step, Sum.Output.Size,
                                            ConstantAddressProvenance::Scalar);
      for (const Use &U : Users->second) {
        auto &Address = const_cast<MedOp &>(*U.Op);
        Address.Opcode = NdOp::INT_ADD;
        Address.Inputs[1 - U.Input] = Moves;
      }
      Changed = true;
    }
  return Changed;
}

/// Finds the values the function is run for: those an operation reads for its
/// effect or a return leaves in a register, and all they are computed from.
void RegionFinder::observe() {
  Observed.clear();
  MedValueMap<llvm::SmallVector<const MedOp *, 1>> Writes;
  MedValueMap<llvm::SmallVector<const PhiNode *, 1>> Merges;
  std::vector<MedValueKey> Work;
  const auto Add = [&](const MedVar &V) {
    if (!V.isConst() && V.Id >= 0 && Observed.insert(medValueKey(V)).second)
      Work.push_back(medValueKey(V));
  };
  const auto AddInputs = [&](const MedOp &Op) {
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (Op.Opcode != NdOp::STORE || !Op.PrologueSave || I != 1)
        Add(Op.Inputs[I]);
  };
  for (const MedCallInfo &Call : Func.CallInfos)
    for (const MedVar &Arg : Call.Args)
      Add(Arg);
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    if (Clobber.PreservedPrefixSize > 0)
      Add(Clobber.PreservedInput);
  visitReturnedRegisters(Func, TRI, Add);
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      Merges[medValueKey(Phi.Output)].push_back(&Phi);
    for (const MedOp &Op : Block.Ops) {
      if (Op.Dead)
        continue;
      if (Op.Output.Size && !Op.Output.isConst())
        Writes[medValueKey(Op.Output)].push_back(&Op);
      if (readsInputsForEffect(Func, TRI, Op))
        AddInputs(Op);
    }
  }
  while (!Work.empty()) {
    const MedValueKey Key = Work.back();
    Work.pop_back();
    if (const auto Phis = Merges.find(Key); Phis != Merges.end())
      for (const PhiNode *Phi : Phis->second) {
        for (const auto &Arm : Phi->Args)
          Add(Arm.second);
        if (Phi->ExceptionalEntry)
          Add(*Phi->ExceptionalEntry);
      }
    if (const auto Ops = Writes.find(Key); Ops != Writes.end())
      for (const MedOp *Op : Ops->second)
        AddInputs(*Op);
  }
}

/// Whether \p V is what the function's caller left in a register it finds
/// unchanged afterwards. Only such a value is stored to be put back: what
/// another register held, a parameter among them, or an operation made is an
/// object's, whether or not something here reads the bytes. `push rax` takes
/// a word of the stack the short way.
bool RegionFinder::keptForCaller(const MedVar &V) const {
  if (V.Kind != MedVar::Reg || (Defined.contains(medValueKey(V)) &&
                                !isEntryLiveInValue(Func, V, V.RegOff)))
    return false;
  MedVar Entered = V;
  Entered.SSAVer = 0;
  return !isIncomingRegisterParameter(&Func, Entered) &&
         (TRI.isLinkRegister(V.RegOff) ||
          TRI.callPreservedPrefixSize(V.RegOff, V.Size, Format) > 0);
}

/// Whether \p Store takes the word it stores to from the stack itself.
bool RegionFinder::pushes(const MedOp &Store) const {
  const MedVar &Address = Store.Inputs[0];
  if (Address.Kind != MedVar::Reg || !TRI.isStackPointer(Address.RegOff))
    return false;
  const auto Moved = Definitions.find(medValueKey(Address));
  return Moved != Definitions.end() && Moved->second->Addr == Store.Addr;
}

/// Finds the reserved bytes. Fails where the function uses a stack pointer it
/// moved by an amount nothing here says.
bool RegionFinder::collectReserved() {
  const int64_t Homes = Layout.EntryStackBase - Layout.CallStackBase;
  if (Homes > 0)
    Reserved.push_back({0, Homes});
  // Only Microsoft's compiler does that.
  bool SavesInHomes = false;
  const auto Stacks = sourceCallStackPointers(Func, Image.Arch, Budget);
  for (MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      MedOp &Op = Block.Ops[I];
      if (Op.Dead)
        continue;
      if (Op.Output.Kind == MedVar::Reg && Op.Output.Id >= 0 &&
          Op.Output.Size && TRI.isStackPointer(Op.Output.RegOff)) {
        const auto Stack = at(Op.Output);
        if (!Stack && !idle(Op.Output))
          return false;
        LowestStack = std::min(LowestStack, Stack.value_or(0));
      }
      if (Op.Opcode == NdOp::STORE && Op.PrologueSave && Op.NumInputs >= 2) {
        const MedVar &Saved = Op.Inputs[1];
        const auto Slot = at(Op.Inputs[0]);
        if (Slot && keptForCaller(Saved)) {
          Reserved.push_back({*Slot, *Slot + int64_t(Saved.Size)});
          SavesInHomes |= hasHomeSlots() && *Slot >= Homes;
        }
        continue;
      }
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      const auto Call = Calls.find({Block.Id, int(I)});
      const MedCallInfo *Info =
          Call == Calls.end() ? nullptr : &Func.CallInfos[Call->second];
      // A bound register argument often occurs twice: on the operation
      // and in Args. Only the same value, width and position share the
      // proof. A raw operand can also be the only view of an argument.
      bool Unbound = false;
      std::optional<unsigned> Physical;
      for (unsigned P = 1; P < Op.NumInputs; ++P) {
        const auto &Arg = Op.Inputs[P];
        if (!derived(Arg) ||
            (Info && detail::boundFrameInput(Info->Args, Op, P)))
          continue;
        if (!Physical)
          Physical = Info ? 0 : transferPointers(Op, nullptr);
        handArgument(Arg, FrameBorrow::Unknown,
                     P <= *Physical ? &Op.Inputs[Op.NumInputs - 1] : nullptr);
        Unbound = true;
      }
      const auto SP = Stacks.find(&Op);
      const auto Stack = SP == Stacks.end() ? std::nullopt : at(SP->second);
      if (!Stack)
        continue;
      Outgoing Area{*Stack, *Stack + Layout.CallStackBase,
                    *Stack + Layout.CallStackBase};
      Area.Borrowed = Unbound;
      bool Known = true;
      if (Info) {
        Known = Info->StackArgumentsCounted;
        const size_t Registers = Layout.Registers.size();
        if (!Info->StackArgumentOffsets.empty()) {
          for (const int64_t Offset : Info->StackArgumentOffsets)
            Area.End = std::max(Area.End,
                                Area.Home + Offset + int64_t(Layout.SlotBytes));
        } else if (Layout.CallStackBase && Info->Args.size() > Registers) {
          // Each position has a register or a word of its own.
          Area.End += int64_t(Info->Args.size() - Registers) * Layout.SlotBytes;
        }
        // Arity identifies the outgoing words, not all the ways the
        // callee can reach them. A separate pointer can lead back here.
        const auto Use = borrow(Call->second);
        Area.Borrowed |=
            Use == FrameBorrow::Unknown || Use == FrameBorrow::Memory;
        if (Area.End > Area.Home && Area.Borrowed)
          touch(Area.Home, uint64_t(Area.End - Area.Home));
      }
      int64_t &Taken = Counted.try_emplace(Area.Stack, Area.Home).first->second;
      if (Known)
        Taken = std::max(Taken, Area.End);
      Area.Counted = Known;
      Passed.emplace(&Op, Area);
    }
  // Its areas are as large as the stack is aligned, and its objects start
  // behind them. Other compilers put one right behind the last argument.
  const bool Rounds =
      llvm::any_of(Counted,
                   [&](const auto &Area) {
                     return Area.second > Area.first &&
                            Area.second != stackAligned(Area.second);
                   }) &&
      (SavesInHomes || madeByMicrosoft());
  for (auto &[Stack, End] : Counted)
    if (End > Stack) {
      if (Rounds)
        End = stackAligned(End);
      Areas.push_back({Stack, End});
    }
  return true;
}

/// Whether the function can only be Microsoft's compiler's.
bool RegionFinder::madeByMicrosoft() const {
  if (Format != BinaryFormat::COFF ||
      (Image.Arch != Arch::X64 && Image.Arch != Arch::AArch64))
    return false;
  // Where others made code of the image as well, the function's own tells.
  if (const auto &Header = Image.COFFRichHeader;
      Header && (madeByMicrosoftTools(*Header) ||
                 (Image.Arch == Arch::X64 && hasMicrosoftCode(*Header) &&
                  encodesLikeMicrosoft(Original, Image))))
    return true;
  return hasHomeSlots() && !Original.empty() &&
         pointsFrameBelowStack(Original.front());
}

/// Whether it is certain what the calls behind a store at \p Disp do with the
/// word there: one takes it, or none does.
bool RegionFinder::callsTell(const MedBlock &Block, size_t Index, int64_t Disp,
                             uint64_t Bytes) {
  bool Certain = true;
  std::set<int> Seen;
  std::vector<std::pair<const MedBlock *, size_t>> Work{{&Block, Index + 1}};
  while (!Work.empty()) {
    const auto [At, From] = Work.back();
    Work.pop_back();
    for (size_t I = From; I < At->Ops.size(); ++I) {
      if (!Budget)
        return false;
      --Budget;
      const auto Call = Passed.find(&At->Ops[I]);
      if (Call == Passed.end() || Disp < Call->second.Home)
        continue;
      if (Disp + int64_t(Bytes) <= Call->second.End)
        return true;
      Certain &= Call->second.Counted;
    }
    for (const int Next : At->Succs)
      if (Seen.insert(Next).second)
        if (const auto Found = BlockIndex.find(Next); Found != BlockIndex.end())
          Work.push_back({&Func.Blocks[Found->second], 0});
  }
  return Certain;
}

/// An address that two ways choose between, or a loop moves, points into the
/// object it starts in: a byte reached through it and the start lie in one.
void RegionFinder::follow(const MedVar &V, int64_t Source) {
  FrameAddressWalk<MedValueKey, MedValueKeyInfo> Walk(medValueKey(V), Source);
  // The first turn locates the object. A counted loop can subsequently
  // reach a saved word, even if each individual step is a constant.
  const auto Follow = [&](const MedVar &To, int64_t At) {
    const auto Key = medValueKey(To);
    if (Walk.leadsTo(Key, At))
      IndexRoots.push_back(Key);
  };
  while (const auto Place = Walk.next()) {
    if (!Budget) {
      Indexed = true;
      return;
    }
    --Budget;
    const auto &[Key, Disp] = *Place;
    if (Arguments.contains(Key))
      Walk.reaches(Disp, 0);
    if (const auto At = Joins.find(Key); At != Joins.end())
      for (const PhiNode *Phi : At->second) {
        // A join at the same fixed base covers its own uses. Keep walking
        // when the address moved: the span back to Source matters then.
        if (Disp == Source && at(Phi->Output) == Source)
          continue;
        Follow(Phi->Output, Disp);
      }
    const auto At = Uses.find(Key);
    if (At == Uses.end())
      continue;
    for (const Use &U : At->second) {
      const MedOp &Op = *U.Op;
      switch (Op.Opcode) {
      case NdOp::COPY:
        Follow(Op.Output, Disp);
        break;
      case NdOp::SELECT:
        if (U.Input)
          Follow(Op.Output, Disp);
        break;
      case NdOp::INT_ADD:
      case NdOp::INT_SUB: {
        const MedVar &Other = Op.Inputs[1 - U.Input];
        if (Other.isConst() && (Op.Opcode == NdOp::INT_ADD || !U.Input)) {
          const auto Step = static_cast<int64_t>(Other.ConstVal);
          const bool Subtracts = Op.Opcode == NdOp::INT_SUB;
          int64_t Next = 0;
          if (Subtracts ? llvm::SubOverflow(Disp, Step, Next)
                        : llvm::AddOverflow(Disp, Step, Next))
            Indexed = true;
          else
            Follow(Op.Output, Next);
        } else if (!derived(Other)) {
          Indexed = true;
        }
        break;
      }
      case NdOp::LOAD:
        if (!idle(Op.Output))
          Walk.reaches(Disp, Op.Output.Size);
        break;
      case NdOp::STORE:
        Walk.reaches(Disp, U.Input ? 0 : Op.Inputs[1].Size);
        break;
      default:
        if (const auto Update = lockedUpdate(Op, U.Input))
          Walk.reaches(Disp, Update->Bytes);
        else if (!readsFrameNumber(Op.Opcode))
          Walk.reaches(Disp, 0);
        break;
      }
    }
  }
  Indexed |= !Walk.complete();
  // An address behind what the object holds is its end.
  for (const FrameRegion &Run : Walk.reached())
    Touches.push_back(
        {std::min(Source, Run.Begin), std::max(Source + 1, Run.End), false});
}

/// Whether a number the function makes of a frame address, a part of one or a
/// mix, may become an address again: the function goes through it to memory,
/// as with a hash it indexes a table with, or hands it on to code that may put
/// the pieces together. The number is then the object's own place, wherever
/// that lies. What the function mixes with the stack guard only comes back to
/// be compared.
bool RegionFinder::addressesByNumber() {
  ValueSet Returned;
  visitReturnedRegisters(Func, TRI, [&](const MedVar &V) {
    if (!V.isConst() && V.Id >= 0)
      Returned.insert(medValueKey(V));
  });
  ValueSet Seen;
  std::vector<MedValueKey> Work;
  const auto Add = [&](const MedVar &V) {
    if (!V.isConst() && V.Id >= 0 && V.Size &&
        Seen.insert(medValueKey(V)).second)
      Work.push_back(medValueKey(V));
  };
  const auto MakesNumber = [&](const MedOp &Op, unsigned Input) {
    if (Op.Opcode == NdOp::SUBBYTES)
      return !Input && Op.Output.Size < Op.Inputs[0].Size;
    if (Op.Opcode == NdOp::INT_AND)
      return Op.NumInputs == 2 && keepsPlace(Op.Inputs[1 - Input]);
    return mixesAddress(Op.Opcode) && !isGuard(Op.Output) &&
           !readsGuard(Op, Input);
  };
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (!Op.Dead)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (derived(Op.Inputs[I]) && MakesNumber(Op, I))
            Add(Op.Output);
  while (!Work.empty()) {
    if (!Budget)
      return true;
    --Budget;
    const MedValueKey Key = Work.back();
    Work.pop_back();
    if (Arguments.contains(Key) || Returned.contains(Key))
      return true;
    if (const auto At = Joins.find(Key); At != Joins.end())
      for (const PhiNode *Phi : At->second)
        Add(Phi->Output);
    const auto At = Uses.find(Key);
    if (At == Uses.end())
      continue;
    for (const Use &U : At->second)
      switch (U.Op->Opcode) {
      // A call's own operands are the registers it was entered with. Which of
      // them it takes its arguments say.
      case NdOp::CALL:
      case NdOp::COND_BR:
        break;
      case NdOp::INDIR_CALL:
        if (!U.Input)
          return true;
        break;
      case NdOp::COPY:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_AND:
      case NdOp::INT_OR:
      case NdOp::INT_XOR:
      case NdOp::INT_LEFT:
      case NdOp::INT_RIGHT:
      case NdOp::INT_ASHR:
      case NdOp::INT_MULT:
      case NdOp::INT_DIV:
      case NdOp::INT_REM:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::INT_NOT:
      case NdOp::INT_NEGATE:
      case NdOp::INT_NEG2:
      case NdOp::SUBBYTES:
      case NdOp::CONCAT:
      case NdOp::SELECT:
        Add(U.Op->Output);
        break;
      default:
        if (comparesValues(U.Op->Opcode)) {
          const MedVar &Other = U.Op->Inputs[1 - U.Input];
          if (Other.isConst() || derived(Other) || idle(U.Op->Output))
            break;
        } else if (readsFrameNumber(U.Op->Opcode)) {
          break;
        }
        return true;
      }
  }
  return false;
}

/// Finds the words arguments travel in: each store that a call takes for one,
/// or that no call takes where others find theirs, and each read that stands
/// before a call for the callee's.
void RegionFinder::collectArgumentWords() {
  std::vector<FrameRegion> Taken;
  for (const auto &[Call, Area] : Passed)
    if (Area.End > Area.Home)
      Taken.push_back({Area.Home, Area.End});
  Taken = joined(std::move(Taken));
  const auto MayPass = [&](int64_t Begin, int64_t End) {
    const auto Run = llvm::partition_point(
        Taken, [&](const FrameRegion &R) { return R.End < End; });
    return Run != Taken.end() && Run->Begin <= Begin;
  };
  for (MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      MedOp &Op = Block.Ops[I];
      if (Op.Dead || Op.SourceObserved ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 && !Op.PrologueSave &&
          Op.Inputs[1].Size) {
        const auto Slot = at(Op.Inputs[0]);
        const int64_t Bytes = Op.Inputs[1].Size;
        if (!Slot || *Slot >= 0 || !MayPass(*Slot, *Slot + Bytes))
          continue;
        if (callsTell(Block, I, *Slot, Op.Inputs[1].Size))
          ArgumentWords.push_back({&Op, &Block, I, *Slot, *Slot + Bytes});
        continue;
      }
      if (Op.Opcode != NdOp::LOAD || !Aligned.empty() ||
          !Arguments.contains(medValueKey(Op.Output)))
        continue;
      const auto Slot = at(Op.Inputs[0]);
      if (!Slot || *Slot >= 0)
        continue;
      size_t At = I + 1;
      while (At < Block.Ops.size() && Block.Ops[At].Addr == Op.Addr &&
             !Passed.contains(&Block.Ops[At]))
        ++At;
      if (At == Block.Ops.size() || Block.Ops[At].Addr != Op.Addr)
        continue;
      const Outgoing &Area = Passed.at(&Block.Ops[At]);
      const auto Call = Calls.find({Block.Id, int(At)});
      if (*Slot >= Area.Home && *Slot + int64_t(Op.Output.Size) <= Area.End &&
          Call != Calls.end() &&
          llvm::any_of(Func.CallInfos[Call->second].Args,
                       [&](const MedVar &Arg) {
                         return !Arg.isConst() &&
                                medValueKey(Arg) == medValueKey(Op.Output);
                       }))
        ArgumentWords.push_back(
            {&Op, &Block, I, *Slot, *Slot + int64_t(Op.Output.Size)});
    }
}

/// Finds what every way to \p Load last stored in its word.
bool RegionFinder::findPassedValue(ArgumentWord &Load) {
  Load.Value.reset();
  std::set<const MedBlock *> Seen;
  std::vector<std::pair<const MedBlock *, size_t>> Work{
      {Load.Block, Load.Index}};
  while (!Work.empty()) {
    const auto [Block, End] = Work.back();
    Work.pop_back();
    bool Found = false;
    for (size_t I = End; I-- > 0 && !Found;) {
      if (!Budget)
        return false;
      --Budget;
      const MedOp &Op = Block->Ops[I];
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        // The callee owns what it was passed.
        const auto Call = Passed.find(&Op);
        if (Call == Passed.end() || Load.Begin < Call->second.End)
          return false;
        continue;
      }
      if (Op.Opcode != NdOp::STORE || Op.Dead || Op.NumInputs != 2)
        continue;
      const auto Slot = at(Op.Inputs[0]);
      if (!Slot || *Slot >= Load.End ||
          *Slot + int64_t(Op.Inputs[1].Size) <= Load.Begin)
        continue;
      if (*Slot > Load.Begin || *Slot + int64_t(Op.Inputs[1].Size) < Load.End)
        return false;
      const int64_t From = Load.Begin - *Slot;
      if (Load.Value &&
          (*Load.Value != Op.Inputs[1] ||
           Load.Value->Size != Op.Inputs[1].Size || Load.From != From))
        return false;
      Load.Value = Op.Inputs[1];
      Load.From = From;
      Found = true;
    }
    if (Found)
      continue;
    if (Block->Preds.empty() || !Block->ExceptionalPreds.empty() ||
        Block == &Func.Blocks.front())
      return false;
    for (const int From : Block->Preds) {
      const auto Before = BlockIndex.find(From);
      if (Before == BlockIndex.end())
        return false;
      const MedBlock &Previous = Func.Blocks[Before->second];
      if (Seen.insert(&Previous).second)
        Work.push_back({&Previous, Previous.Ops.size()});
    }
  }
  return Load.Value.has_value();
}

/// Whether a callee is known to take the bytes from \p Begin to \p End: no
/// object of the function's lies there.
bool RegionFinder::calleesTake(int64_t Begin, int64_t End) const {
  return llvm::any_of(Counted, [&](const auto &Area) {
    return Begin >= Area.first + int64_t(Layout.CallStackBase) &&
           End <= Area.second;
  });
}

/// An argument's word nothing else reaches belongs to the call, which names
/// what it passes. The others are bytes of the frame like any: those of a
/// record a call seems to pass whose address goes to it, or that an index
/// picks one of. Returns those among them that no object spans and no address
/// leads to, which the function no longer touches: each is an object of its
/// own.
std::vector<FrameRegion> RegionFinder::settleArgumentWords() {
  const std::vector<FrameRegion> Kept = joined(Reserved);
  std::vector<int64_t> Handed, Backward;
  for (const Touch &T : Touches)
    if (T.Address) {
      Handed.push_back(T.Begin);
      if (!T.Forward)
        Backward.push_back(T.Begin);
    }
  llvm::sort(Handed);
  llvm::sort(Backward);
  // An address leads as far as no reserved byte lies between: up from its own
  // place, and down where the word can be of the object it points into.
  const auto Leads = [&](int64_t Begin, int64_t End, bool Callees) {
    const auto Above = llvm::partition_point(
        Kept, [&](const FrameRegion &R) { return R.Begin < End; });
    const auto From =
        Above == Kept.begin()
            ? Handed.begin()
            : llvm::lower_bound(Handed, std::min(std::prev(Above)->End, Begin));
    if (From == Handed.end())
      return false;
    if (*From < End || Callees)
      return *From < End;
    // A forward borrow of a later field says nothing about any earlier
    // word, even when the callee's full arity is unknown.
    const auto Back = llvm::lower_bound(Backward, End);
    return Back != Backward.end() &&
           (Above == Kept.end() || *Back <= Above->Begin);
  };
  llvm::sort(ArgumentWords, [](const ArgumentWord &A, const ArgumentWord &B) {
    return std::tie(A.Begin, A.End) < std::tie(B.Begin, B.End);
  });
  for (size_t First = 0, Last = 0; First < ArgumentWords.size(); First = Last) {
    const int64_t Begin = ArgumentWords[First].Begin;
    int64_t End = ArgumentWords[First].End;
    for (Last = First + 1;
         Last < ArgumentWords.size() && ArgumentWords[Last].Begin < End; ++Last)
      End = std::max(End, ArgumentWords[Last].End);
    const auto Words =
        llvm::MutableArrayRef(ArgumentWords).slice(First, Last - First);
    // Whether no object lies there: a callee is known to take those bytes, or
    // the store itself takes them from the stack.
    const bool Callees = llvm::all_of(Words, [&](const ArgumentWord &Word) {
      return (Word.Op->Opcode == NdOp::STORE && pushes(*Word.Op)) ||
             calleesTake(Word.Begin, Word.End);
    });
    if (!HandlerReads || touches(Begin, End) || (Indexed && !Callees) ||
        Leads(Begin, End, Callees) ||
        !llvm::all_of(Words, [&](ArgumentWord &Word) {
          return Word.Op->Opcode == NdOp::STORE || findPassedValue(Word);
        })) {
      for (const ArgumentWord &Word : Words)
        touch(Word.Begin, uint64_t(Word.End - Word.Begin));
      continue;
    }
    for (const ArgumentWord &Word : Words) {
      MedOp &Op = *Word.Op;
      if (Op.Opcode == NdOp::STORE) {
        Op.PrologueSave = true;
        if (pushes(Op))
          Areas.push_back({Word.Begin, Word.End});
        continue;
      }
      Op.Inputs[0] = *Word.Value;
      if (Word.Value->Size == Op.Output.Size) {
        Op.Opcode = NdOp::COPY;
        Op.NumInputs = 1;
      } else {
        // SUBBYTES counts from the least significant byte.
        const uint64_t From =
            archLittleEndian(Image.Arch)
                ? uint64_t(Word.From)
                : Word.Value->Size - Op.Output.Size - uint64_t(Word.From);
        Op.Opcode = NdOp::SUBBYTES;
        Op.Inputs[1] =
            MedVar::makeConst(From, 4, ConstantAddressProvenance::Scalar);
        Op.NumInputs = 2;
      }
    }
  }
  const auto IsIn = [](const Touch &T, const FrameRegion &R) {
    return R.Begin <= T.Begin && T.End <= R.End;
  };
  // Even at the lowest SP, a counted word or a home is not independent
  // if the call can also reach it through an interior pointer.
  const bool PrivateBottom = llvm::none_of(Passed, [&](const auto &Call) {
    return Call.second.Stack == LowestStack && Call.second.Borrowed;
  });
  std::vector<FrameRegion> Own;
  for (const auto &[Stack, End] : Counted) {
    // Above a stack pointer that moves on, a later object can lie over what a
    // call passed before.
    const bool Lowest = Stack == LowestStack;
    const FrameRegion Area{Stack + (Lowest ? 0 : Layout.CallStackBase), End};
    std::vector<FrameRegion> Words;
    // An address at the end of a word is that of the next one.
    for (const Touch &T : Touches)
      if (!T.Address && IsIn(T, Area))
        Words.push_back({T.Begin, T.End});
    for (const FrameRegion &Run : joined(std::move(Words)))
      if (!Leads(Run.Begin, Run.End, Lowest && PrivateBottom) &&
          llvm::none_of(Touches, [&](const Touch &T) {
            return T.Begin < Run.End && Run.Begin < T.End && !IsIn(T, Run);
          }))
        Own.push_back(Run);
    llvm::erase_if(Touches, [&](const Touch &T) {
      return llvm::any_of(Own,
                          [&](const FrameRegion &R) { return IsIn(T, R); });
    });
  }
  return Own;
}

/// Whether \p V is the image's security cookie mixed with a frame address,
/// which a function keeps in a word of its own to compare it at the end.
bool RegionFinder::isGuard(const MedVar &V) const {
  // The value \p Of copies: a function with handlers can keep the copies.
  const auto CopiedFrom = [&](MedVar Of) {
    for (unsigned Depth = 0; Depth < 8 && !Of.isConst(); ++Depth) {
      const auto At = Definitions.find(medValueKey(Of));
      if (At == Definitions.end() || At->second->Opcode != NdOp::COPY)
        break;
      Of = At->second->Inputs[0];
    }
    return Of;
  };
  const auto DefinitionOf = [&](const MedVar &Of) -> const MedOp * {
    const MedVar From = CopiedFrom(Of);
    const auto At = From.isConst() ? Definitions.end()
                                   : Definitions.find(medValueKey(From));
    return At == Definitions.end() || At->second->Opcode == NdOp::COPY
               ? nullptr
               : At->second;
  };
  const MedOp *Mix =
      Image.DynInfo.SecurityCookieRVA ? DefinitionOf(V) : nullptr;
  if (!Mix || Mix->Opcode != NdOp::INT_XOR || Mix->NumInputs != 2)
    return false;
  return llvm::any_of(llvm::seq(0u, 2u), [&](unsigned I) {
    const MedOp *Cookie = DefinitionOf(Mix->Inputs[I]);
    if (!derived(Mix->Inputs[1 - I]) || !Cookie || Cookie->Opcode != NdOp::LOAD)
      return false;
    const MedVar Place = CopiedFrom(Cookie->Inputs[0]);
    return Place.isConst() &&
           Place.ConstVal == Image.Base + Image.DynInfo.SecurityCookieRVA;
  });
}

/// Whether \p Mix, one input of which is a frame address, takes that address
/// out of the guard again to compare what is left with the cookie.
bool RegionFinder::readsGuard(const MedOp &Mix, unsigned Address) {
  if (Mix.Opcode != NdOp::INT_XOR || Mix.NumInputs != 2)
    return false;
  MedVar V = Mix.Inputs[1 - Address];
  for (unsigned Depth = 0; Depth < 8 && !V.isConst(); ++Depth) {
    const auto Definition = Definitions.find(medValueKey(V));
    if (Definition == Definitions.end())
      return false;
    const MedOp &Op = *Definition->second;
    if (Op.Opcode == NdOp::LOAD) {
      const auto Slot = at(Op.Inputs[0]);
      return Slot && Guards.contains(*Slot);
    }
    if (Op.Opcode != NdOp::COPY)
      return false;
    V = Op.Inputs[0];
  }
  return false;
}

/// Finds the words that hold the image's security cookie, or the guard of
/// the C library's stack protector.
void RegionFinder::collectGuards() {
  Guards = stackGuardWords(Func, Image, [&](const MedVar &V) { return at(V); });
  if (!Image.DynInfo.SecurityCookieRVA)
    return;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (!Op.Dead && !Op.PrologueSave && Op.Opcode == NdOp::STORE &&
          Op.NumInputs == 2 && derived(Op.Inputs[0]))
        if (const auto Slot = at(Op.Inputs[0]);
            Slot && *Slot < 0 && isGuard(Op.Inputs[1]))
          Guards.insert(*Slot);
}

/// A recovered argument list must still agree with its operation.
unsigned RegionFinder::transferPointers(const MedCallInfo &Call) const {
  if (!Call.ArgumentsFromPrototype || Call.SourceCallHint ||
      Call.ArgumentsInCalleeRegisterOrder || Call.VarArgFixedCount >= 0 ||
      !Call.TargetAddr)
    return 0;
  const auto Block = BlockIndex.find(Call.BlockId);
  if (Block == BlockIndex.end())
    return 0;
  const auto &Ops = Func.Blocks[Block->second].Ops;
  if (size_t(Call.OpIdx) >= Ops.size())
    return 0;
  const MedOp &Site = Ops[Call.OpIdx];
  if (Site.Opcode != (Call.IsIndirect ? NdOp::INDIR_CALL : NdOp::CALL))
    return 0;
  for (unsigned I = 1; I < Site.NumInputs; ++I)
    if (!detail::boundFrameInput(Call.Args, Site, I))
      return 0;
  return transferPointers(Site, &Call);
}

/// Which leading arguments are buffers counted by the last one. A declaration
/// or a complete register summary gives the positions; only an actual
/// import gives the memory effects. A used result can carry an alias.
unsigned RegionFinder::transferPointers(const MedOp &Site,
                                        const MedCallInfo *Call) const {
  if (Site.Dead || Site.IsTailCall || !Site.NumInputs || Site.SourceCallHint ||
      Site.CalleeVariadicFrom >= 0 || Site.CalleeVariadicRegisterFrom >= 0 ||
      (Site.Output.Size && !idle(Site.Output)))
    return 0;
  if (!Call && (Site.CalleeRegisterArgs != Site.NumInputs - 1 ||
                Site.CalleeStackArgs != 0 || Site.CalleeVectorArgs > 0 ||
                Site.CalleeVectorSlots || Site.X87ArgumentInput ||
                Site.RegisterContract != CallRegisterContract::Platform))
    return 0;
  const llvm::ArrayRef<MedVar> Args =
      Call ? llvm::ArrayRef<MedVar>(Call->Args)
           : llvm::ArrayRef<MedVar>(Site.Inputs.data() + 1, Site.NumInputs - 1);
  if (Args.empty() || Args.back().Size != TRI.PointerSize ||
      (Args.back().isConst() && !Args.back().ConstVal))
    return 0;
  const auto Lookup = [&](const MedVar &V) -> const MedOp * {
    const auto D = Definitions.find(medValueKey(V));
    return D == Definitions.end() ? nullptr : D->second;
  };
  // A classified borrow has already checked the binding at this site.
  const va_t Target = Call && !Borrows.empty()
                          ? Call->TargetAddr
                          : frameBorrowImport(Func, Image, Site, Lookup);
  if (!Target || (Call && Target != Call->TargetAddr) ||
      UserPrototypes.count(Target))
    return 0;
  return importBytePointerCount(Image, Target, Args.size());
}

/// A callee may inspect an address even if its caller never masks it.
/// Only a proof of what the callee does with it can rule that out.
void RegionFinder::handArgument(const MedVar &Arg, FrameBorrow Use,
                                const MedVar *Count) {
  const bool MayReadBits =
      Use != FrameBorrow::Forward && Use != FrameBorrow::Memory;
  if (const auto Disp = at(Arg)) {
    // A buffer is still a memory-only operand when the count is a run-time
    // value. Leave the extent open: only a known span can bound the tail.
    const uint64_t Bytes = Count && Count->isConst() ? Count->ConstVal : 0;
    const bool Buffer = Count && Arg.Size == TRI.PointerSize && *Disp < 0 &&
                        llvm::isInt<32>(*Disp) &&
                        *Disp >= std::min(-Func.FrameSize, LowestStack) &&
                        Bytes <= uint64_t(-*Disp);
    hand(*Disp, Use == FrameBorrow::Forward, Buffer ? Bytes : 0);
    if (MayReadBits && !Buffer)
      LowBits.push_back(*Disp);
  } else {
    OpenAddress = true;
    MovingLowBits |= MayReadBits;
  }
}

/// Finds the bytes the function touches, but for the words arguments travel in.
bool RegionFinder::collectTouches() {
  collectArgumentWords();
  for (const ArgumentWord &Word : ArgumentWords)
    Travels.insert(Word.Op);
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis) {
      if (!derived(Phi.Output) || idle(Phi.Output))
        continue;
      // Even a join with a proved displacement can survive as a run-time
      // base in the C views. A later access through that base must reach
      // the same bytes as a direct access (including a stack guard).
      if (const auto Base = at(Phi.Output)) {
        if (Uses.contains(medValueKey(Phi.Output)))
          follow(Phi.Output, *Base);
        continue;
      }
      const auto Arm = [&](const MedVar &V) {
        if (const auto Source = at(V)) {
          hand(*Source);
          follow(Phi.Output, *Source);
        }
      };
      for (const auto &Incoming : Phi.Args)
        if (derived(Incoming.second))
          Arm(Incoming.second);
      if (Phi.ExceptionalEntry && derived(*Phi.ExceptionalEntry))
        Arm(*Phi.ExceptionalEntry);
    }
    for (const MedOp &Op : Block.Ops)
      if (!Op.Dead && !Op.PrologueSave)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (derived(Op.Inputs[I]))
            collectUse(Op, I);
  }
  for (const auto &[Index, Call] : llvm::enumerate(Func.CallInfos)) {
    const FrameBorrow Use = borrow(Index);
    std::optional<unsigned> Pointers;
    for (const auto &[I, Arg] : llvm::enumerate(Call.Args)) {
      if (!derived(Arg))
        continue;
      if (!Pointers)
        Pointers = Borrows.empty() || Use == FrameBorrow::Import
                       ? transferPointers(Call)
                       : 0;
      handArgument(Arg, Use, I < *Pointers ? &Call.Args.back() : nullptr);
    }
  }
  if (HandlerReads)
    for (const auto &[Begin, End] : *HandlerReads)
      touch(Begin, uint64_t(End - Begin));
  if (Func.IsVariadic)
    joinUnnamedArguments();
  return Budget && collectIndexedAccesses();
}

/// The last possible start is not the end of an access. Account for the
/// entire interval before deciding that a word is only passed to a callee
/// or that a saved register separates objects. A bound is not evidence of
/// storage outside the machine frame.
bool RegionFinder::collectIndexedAccesses() {
  if (Moving.empty() || IndexRoots.empty())
    return true;
  ValueSet Varying;
  Varying.insert(IndexRoots.begin(), IndexRoots.end());
  if (!propagate(Varying, IndexRoots))
    return false;
  // follow() has already accounted for each fixed arm and the width at
  // each use. Taking their convex hull could connect unrelated objects
  // through a saved register which neither arm touches.
  size_t Count = 0;
  for (size_t I = 0; I < Moving.size(); ++I)
    if (Varying.contains(medValueKey(Moving[I]))) {
      Moving[Count] = Moving[I];
      Widths[Count++] = Widths[I];
    }
  if (!Count)
    return true;
  Moving.resize(Count);
  Widths.resize(Count);
  auto Ranges =
      entryStackOffsetRanges(Func, Moving, Image.Arch, Format, Func.EntryKind);
  llvm::SmallVector<bool, 4> FromWalk;
  if (llvm::is_contained(Ranges, std::nullopt)) {
    for (const auto &Range : Ranges)
      FromWalk.push_back(!Range);
    boundCountedFrameCursors(Func, Moving, Ranges, Entry, Budget);
  }
  const int64_t First = std::min(-Func.FrameSize, LowestStack);
  const int64_t Last = std::max<int64_t>(Func.FrameHeadroom, 0);
  ValueSet Relative;
  if (!Differences.empty()) {
    Relative.insert(Differences.begin(), Differences.end());
    if (!propagate(Relative, Differences))
      return false;
  }
  for (const auto &[I, Address] : llvm::enumerate(Moving)) {
    const auto &Range = Ranges[I];
    const uint64_t Bytes = Widths[I];
    // An ordinary index picks a byte of the objects kept together below.
    // After subtracting a variable origin even the starting place can be
    // lost. Keep the layout unless the displacement is proved independently.
    if (!Range || Range->Min < First || Range->Min >= Last) {
      if (Relative.contains(medValueKey(Address)))
        return false;
      continue;
    }
    // An independent bound on a starting index and on a trip count may
    // extend far beyond the frame. It still proves where the walk starts,
    // not that the program uses every saved register and incoming slot as
    // storage. Keep the objects together and protect outgoing words above
    // that lower bound, just as for an ordinary indexed base.
    if (!FromWalk.empty() && FromWalk[I] && Range->Max >= Last &&
        Relative.contains(medValueKey(Address))) {
      hand(Range->Min);
      touch(Range->Min, Bytes);
      continue;
    }
    // A direct index can select a byte in a saved word even if its
    // bound also includes addresses above the frame.
    const int64_t Top = std::min(Range->Max, Last);
    // Like the fixed displacements below, both ends must fit the
    // materialized frame. Check before taking their signed distance.
    if (!llvm::isInt<32>(Range->Min) || !llvm::isInt<32>(Top))
      return false;
    touch(Range->Min, uint64_t(Top - Range->Min) + (Top < Last ? Bytes : 0));
  }
  return Budget != 0;
}

/// A walk of the unnamed arguments goes from one word to the next: from the
/// first one whose slot the function uses to the last one a caller passes they
/// are one object.
void RegionFinder::joinUnnamedArguments() {
  const int64_t Homes = Layout.EntryStackBase - Layout.CallStackBase;
  int64_t First = Layout.EntryStackBase;
  int64_t Last = std::max(First, Func.VariadicOverflowBase +
                                     int64_t(Func.VariadicOverflowCount) *
                                         int64_t(Layout.SlotBytes));
  for (const Touch &T : Touches)
    if (T.Begin >= Homes) {
      First = std::min(First, T.Begin);
      Last = std::max(Last, T.End);
    }
  if (First == Last)
    return;
  Reserved.push_back({0, First});
  touch(First, uint64_t(Last - First));
}

/// Notes what \p Op does with the frame address it takes as \p Input. One
/// whose place nothing here says was noted where the function chose it.
void RegionFinder::collectUse(const MedOp &Op, unsigned Input) {
  // collectReserved accounted for operands not also in the argument
  // list. The target itself is not an argument.
  if (Input && (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL))
    return;
  const auto Disp = at(Op.Inputs[Input]);
  const auto Access = [&](uint64_t Bytes) {
    if (Disp)
      touch(*Disp, Bytes);
    else {
      Moving.push_back(Op.Inputs[Input]);
      Widths.push_back(std::max<uint64_t>(Bytes, 1));
    }
  };
  switch (Op.Opcode) {
  case NdOp::LOAD:
    if (Op.ReturnAddressRead || Travels.contains(&Op) ||
        (idle(Op.Output) && !Op.SourceObserved))
      return;
    Access(Op.Output.Size);
    if (Disp && *Disp >= 0)
      ReadHomes.insert(*Disp);
    return;
  case NdOp::STORE:
    if (Travels.contains(&Op))
      return;
    if (Input) {
      if (Disp)
        hand(*Disp);
      return;
    }
    Access(Op.Inputs[1].Size);
    if (Disp && *Disp >= 0)
      StoredHomes.insert(*Disp);
    return;
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::SUBBYTES:
    if (Disp && !at(Op.Output) && !idle(Op.Output))
      hand(*Disp);
    return;
  case NdOp::SELECT:
    if (Input && Disp && !at(Op.Output) && !idle(Op.Output)) {
      hand(*Disp);
      follow(Op.Output, *Disp);
    }
    return;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB: {
    if (at(Op.Output) || idle(Op.Output))
      return;
    if (Disp)
      hand(*Disp);
    // The distance of two frame addresses is a number.
    const MedVar &Other = Op.Inputs[1 - Input];
    if (Op.Opcode == NdOp::INT_SUB && (Input || derived(Other)))
      return;
    if (!Other.isConst()) {
      if (Op.Opcode == NdOp::INT_SUB)
        Differences.push_back(medValueKey(Op.Output));
      IndexRoots.push_back(medValueKey(Op.Output));
      Indexed = true;
    }
    return;
  }
  case NdOp::INT_AND:
  case NdOp::INT_OR: {
    if (at(Op.Output) || idle(Op.Output))
      return;
    // The low bits of an address are a number.
    const MedVar &Mask = Op.Inputs[1 - Input];
    if (Op.Opcode == NdOp::INT_AND && isLowMask(Mask)) {
      if (Disp && ByNumber && keepsPlace(Mask))
        hand(*Disp);
      return;
    }
    if (Disp)
      hand(*Disp);
    IndexRoots.push_back(medValueKey(Op.Output));
    Indexed = true;
    return;
  }
  default:
    break;
  }
  if (const auto Update = lockedUpdate(Op, Input)) {
    // One on the return address goes to the compiled function's own.
    if (Op.SourceReturnSlotOffset)
      return;
    if (Disp && Update->Keeps && idle(Op.Output))
      Fences.push_back({*Disp, *Disp + int64_t(Update->Bytes)});
    else
      Access(Update->Bytes);
    return;
  }
  if (!Disp)
    return;
  if (comparesValues(Op.Opcode) && !Op.Inputs[1 - Input].isConst() &&
      !idle(Op.Output))
    Compared.insert(*Disp);
  // Two addresses are told apart by where their bytes lie, and a number that
  // leads to memory by where its byte does.
  if (!readsFrameNumber(Op.Opcode) ||
      (comparesValues(Op.Opcode) && derived(Op.Inputs[1 - Input])) ||
      (ByNumber && mixesAddress(Op.Opcode) && !isGuard(Op.Output) &&
       !readsGuard(Op, Input)))
    hand(*Disp);
}

/// Takes the guard's words out of what the function touches: no object spans
/// one, and no address leads there.
std::vector<FrameRegion> RegionFinder::takeGuardWords() {
  const int64_t Word = TRI.PointerSize;
  std::vector<FrameRegion> Own;
  for (const int64_t Guard : Guards)
    if (llvm::none_of(Touches, [&](const Touch &T) {
          return T.Begin < Guard + Word && T.End > Guard &&
                 (T.Begin != Guard || T.End != Guard + Word);
        }))
      Own.push_back({Guard, Guard + Word});
  llvm::erase_if(Touches, [&](const Touch &T) {
    return llvm::any_of(
        Own, [&](const FrameRegion &R) { return R.Begin == T.Begin; });
  });
  return Own;
}

/// The runs of \p Words between objects. One that an object reaches into
/// separates nothing there. The lowest ends where the first object begins:
/// below it nothing lives across a call.
std::vector<FrameRegion>
RegionFinder::clearRuns(std::vector<FrameRegion> Words) const {
  std::vector<FrameRegion> Clear;
  for (const FrameRegion &Run : joined(std::move(Words))) {
    const bool Lowest = Touches.front().Begin >= Run.Begin;
    int64_t End = Run.End;
    for (const Touch &T : Touches) {
      // The first address past an object is still its own.
      if (T.Begin >= Run.End || T.End <= Run.Begin ||
          (T.Address && T.Begin == Run.Begin && !Lowest))
        continue;
      End = std::min(End, Lowest ? T.Begin : Run.Begin);
    }
    if (End > Run.Begin)
      Clear.push_back({Run.Begin, End});
  }
  return Clear;
}

/// The reserved bytes that separate objects. An object below the stack
/// pointer of a call is not alive then, and may reach over what the call
/// passes. One that lies where a call may take a word shows only that the
/// call takes none there: the saved registers beside it separate as before.
std::vector<FrameRegion> RegionFinder::separators() const {
  const auto Object =
      llvm::find_if(Touches, [](const Touch &T) { return T.Address; });
  std::vector<FrameRegion> Passing;
  llvm::copy_if(Areas, std::back_inserter(Passing),
                [&](const FrameRegion &Area) {
                  return Object == Touches.end() || Object->Begin >= Area.Begin;
                });
  std::vector<FrameRegion> Clear = clearRuns(Reserved);
  llvm::append_range(Clear, clearRuns(std::move(Passing)));
  return joined(std::move(Clear));
}

/// The caller's part of the frame is not the function's. Without a return
/// address between them the entry stack pointer itself separates the two. Not
/// where the ABI passes an argument partly in registers and leaves those no
/// words of their own: the callee stores them right below the ones on the
/// stack, and has one object of both.
void RegionFinder::splitAtEntry(std::vector<FrameRegion> &Regions) const {
  if (Image.Arch != Arch::AArch64 && !Layout.CallStackBase)
    return;
  const auto Spans = llvm::find_if(
      Regions, [](const FrameRegion &R) { return R.Begin < 0 && R.End > 0; });
  if (Spans == Regions.end() || llvm::any_of(Touches, [](const Touch &T) {
        return (T.Begin < 0 && T.End > 0) || (T.Address && !T.Begin);
      }))
    return;
  const FrameRegion Whole = *Spans;
  const bool Below = touches(Whole.Begin, 0), Above = touches(0, Whole.End);
  *Spans = Below ? FrameRegion{Whole.Begin, 0} : FrameRegion{0, Whole.End};
  if (Below && Above)
    Regions.insert(std::next(Spans), {0, Whole.End});
}

/// Win64 gives each argument a slot of its own, and none holds a wider one.
/// A slot whose address goes on takes the stored ones above it along that
/// nothing here reads: that is how a variadic routine finds its arguments.
void RegionFinder::splitArgumentSlots(std::vector<FrameRegion> &Regions) const {
  if (!hasHomeSlots() || Indexed)
    return;
  const int64_t Slot = Layout.SlotBytes;
  const int64_t Homes = Layout.EntryStackBase - Layout.CallStackBase;
  const auto Unread = [&](int64_t Begin, int64_t End) {
    const auto Has = [&](const std::set<int64_t> &Slots) {
      const auto First = Slots.lower_bound(Begin);
      return First != Slots.end() && *First < End;
    };
    return Has(StoredHomes) && !Has(ReadHomes);
  };
  std::vector<FrameRegion> Split;
  for (const FrameRegion &R : Regions) {
    if (R.Begin < Homes) {
      Split.push_back(R);
      continue;
    }
    // Whether the last slot goes on, and whether an address of it does.
    bool Open = false, HandsOn = false;
    for (int64_t At = R.Begin, Next; At < R.End; At = Next) {
      if (!Open) {
        // The next slot anything touches.
        const auto Used =
            llvm::find_if(Touches, [&](const Touch &T) { return T.End > At; });
        if (Used == Touches.end())
          break;
        At = std::max(At, Homes + (Used->Begin - Homes) / Slot * Slot);
        if (At >= R.End)
          break;
      }
      Next = std::min(R.End, Homes + ((At - Homes) / Slot + 1) * Slot);
      bool Crosses = false, Handed = false;
      for (const Touch &T : Touches) {
        Crosses |= T.Begin < At && T.End > At;
        Handed |= T.Address && T.Begin >= At && T.Begin < Next;
      }
      if (Open && (Crosses || (HandsOn && Unread(At, Next)))) {
        Split.back().End = Next;
        HandsOn |= Handed;
        continue;
      }
      Open = touches(At, Next);
      HandsOn = Open && Handed;
      if (Open)
        Split.push_back({At, Next});
    }
  }
  Regions = std::move(Split);
}

/// Gives each fence a word: the bytes of an object where it has some there,
/// else its own.
void RegionFinder::keepFences(std::vector<FrameRegion> &Regions) const {
  for (FrameRegion Word : Fences) {
    const auto First = llvm::find_if(
        Regions, [&](const FrameRegion &R) { return R.End > Word.Begin; });
    auto Last = First;
    for (; Last != Regions.end() && Last->Begin < Word.End; ++Last) {
      Word.Begin = std::min(Word.Begin, Last->Begin);
      Word.End = std::max(Word.End, Last->End);
    }
    Regions.insert(Regions.erase(First, Last), Word);
  }
}

/// Joins two regions that meet at an address the function hands on, or tells
/// from one a callee may have made: with an address of the first one gone on
/// as well, it may be that of the byte past an object there, which has no
/// other place than behind it.
void RegionFinder::joinAtEnds(std::vector<FrameRegion> &Regions) const {
  const auto HandsOn = [&](int64_t Begin, int64_t End) {
    return llvm::any_of(Touches, [&](const Touch &T) {
      return T.Address && T.Begin >= Begin && T.Begin < End;
    });
  };
  for (size_t I = 1; I < Regions.size();) {
    FrameRegion &Before = Regions[I - 1];
    const int64_t Border = Before.End;
    if (Border == Regions[I].Begin &&
        (Compared.contains(Border) || HandsOn(Border, Border + 1)) &&
        HandsOn(Before.Begin, Border)) {
      Before.End = Regions[I].End;
      Regions.erase(Regions.begin() + I);
    } else {
      ++I;
    }
  }
}

/// Whether the function forms an address outside its frame, which spans what
/// its accesses and its stack pointer reach. A compiler moves the base of an
/// array there and takes the rest back with the index: nothing here says
/// which object that leads to.
bool RegionFinder::pointsOutside() const {
  int64_t Begin = std::min(-Func.FrameSize, LowestStack);
  int64_t End = std::max<int64_t>(Func.FrameHeadroom, 0);
  for (const Touch &T : Touches)
    if (!T.Address) {
      Begin = std::min(Begin, T.Begin);
      End = std::max(End, T.End);
    }
  return llvm::any_of(Touches, [&](const Touch &T) {
    return T.Begin < Begin || T.Begin > End;
  });
}

/// When every handed address has a byte count, the last access (including
/// those by the transfers themselves) bounds the private storage they
/// need. Do not move a start or close a hole between two observed bytes.
void RegionFinder::limitTransferTails(std::vector<FrameRegion> &Regions) const {
  if (OpenAddress || !HasTransfer || Indexed || ByNumber || !Moving.empty() ||
      !Compared.empty() || !Fences.empty() || !Guards.empty() ||
      !HandlerReads || !HandlerReads->empty() || Func.IsVariadic)
    return;
  auto It = Touches.begin();
  for (FrameRegion &R : Regions) {
    if (R.End > 0)
      break;
    while (It != Touches.end() && It->Begin < R.Begin)
      ++It;
    bool Transferred = false;
    int64_t End = R.Begin;
    for (; It != Touches.end() && It->Begin < R.End; ++It) {
      Transferred |= It->Address;
      End = std::max(End, It->End);
    }
    if (Transferred && End < R.End)
      R.End = End;
  }
}

/// Divides the frame where reserved bytes lie between its objects.
std::vector<FrameRegion> RegionFinder::partition() {
  std::vector<FrameRegion> Own = settleArgumentWords();
  llvm::append_range(Own, takeGuardWords());
  llvm::append_range(Reserved, Own);
  std::vector<FrameRegion> Regions;
  if (!Touches.empty()) {
    llvm::sort(Touches);
    Touches.erase(std::unique(Touches.begin(), Touches.end()), Touches.end());
    int64_t Begin =
        std::min({Touches.front().Begin, -Func.FrameSize, LowestStack});
    // An uncounted outgoing area may extend beyond the last word the
    // ABI guarantees. Do not duplicate its unused prefix when every
    // address handed on is known to lead only forward. An interior
    // pointer or an independent observer keeps the original boundary.
    if (!Indexed && !ByNumber && HandlerReads && HandlerReads->empty() &&
        llvm::any_of(Touches, [](const Touch &T) { return T.Forward; }) &&
        llvm::none_of(Touches,
                      [](const Touch &T) { return T.Address && !T.Forward; }))
      Begin = Touches.front().Begin;
    int64_t End = Func.FrameHeadroom;
    for (const Touch &T : Touches)
      End = std::max(End, T.End);
    const auto Add = [&](int64_t First, int64_t Last) {
      if (First < Last && touches(First, Last))
        Regions.push_back({First, Last});
    };
    for (const FrameRegion &Run : separators()) {
      Add(Begin, Run.Begin);
      Begin = std::max(Begin, Run.End);
    }
    Add(Begin, End);
    splitAtEntry(Regions);
    splitArgumentSlots(Regions);
    if (Indexed && Regions.size() > 1)
      Regions = {{Regions.front().Begin, Regions.back().End}};
  }
  for (const FrameRegion &Word : Own)
    if (llvm::none_of(Regions, [&](const FrameRegion &R) {
          return R.Begin < Word.End && Word.Begin < R.End;
        }))
      Regions.push_back(Word);
  llvm::sort(Regions, [](const FrameRegion &A, const FrameRegion &B) {
    return A.Begin < B.Begin;
  });
  keepFences(Regions);
  joinAtEnds(Regions);
  limitTransferTails(Regions);
  return Regions;
}

/// Whether \p Call can return again: a setjmp, or a capture of the registers
/// that another routine resumes from.
static bool returnsAgain(const MedCallInfo &Call, const BinaryImage &Image) {
  const auto Resumes = [](llvm::StringRef Name) {
    Name.consume_front("__imp_");
    return libc::isReturnsTwiceFunction(Name) || Name == "getcontext" ||
           Name == "RtlCaptureContext";
  };
  return Resumes(Call.TargetName) ||
         (Call.TargetAddr && Resumes(importCalleeName(Image, Call.TargetAddr)));
}

/// Below a single stack mask the outgoing area can still be exact. Count
/// from the aligned SP and keep the entry side wholly above that boundary.
/// Removing the unknown padding preserves disjointness across the boundary,
/// but does not give an entry displacement for any aligned local. Use this
/// order only for deciding which stores the call already accounts for.
void RegionFinder::settleRealignedArguments() {
  if (Image.Arch != Arch::X86 || Format != BinaryFormat::COFF ||
      Func.ExceptionMetadata || !HandlerReads || !HandlerReads->empty() ||
      Func.Blocks.size() != 1 || Func.CallInfos.empty() || !Passed.empty() ||
      Layout.CallStackBase || Layout.SlotBytes != TRI.PointerSize)
    return;
  const auto &Block = Func.Blocks.front();
  if (!Block.Phis.empty() || !Block.Succs.empty() ||
      !Block.ExceptionalSuccs.empty() || Block.Ops.size() > Budget)
    return;
  const auto Roots = entryStackRealignmentRoots(Func, Image.Arch, Format);
  if (Roots.size() != 1)
    return;
  const auto Root = Definitions.find(medValueKey(Roots.front()));
  if (Root == Definitions.end())
    return;
  const auto &Mask = *Root->second;
  const auto Before =
      Entry.offset(Mask.Inputs[Mask.Inputs[0].isConst() ? 1 : 0]);
  if (!Before || *Before > 0 || !llvm::isInt<32>(*Before))
    return;

  // Require exact stack addresses throughout. In particular a saved EBP
  // may reach back below the mask and read an otherwise unused argument.
  std::vector<MedVar> Values;
  const auto Note = [&](const MedVar &V) {
    if (derived(V))
      Values.push_back(V);
  };
  for (const MedOp &Op : Block.Ops) {
    if (Op.Dead)
      continue;
    if (Op.NumInputs + 1u > Budget)
      return;
    Budget -= Op.NumInputs + 1;
    if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::INDIR_CALL ||
        Op.Output.Kind == MedVar::Stack || !Op.IntrinsicOutputs.empty() ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return;
    if (Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::LOAD) {
      const bool Store = Op.Opcode == NdOp::STORE;
      if (Op.NumInputs != (Store ? 2 : 1) ||
          !(Store ? Op.Inputs[1].Size : Op.Output.Size) ||
          (!Op.Inputs[0].isConst() && !derived(Op.Inputs[0])))
        return;
    }
    Note(Op.Output);
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      if (Op.Inputs[I].Kind == MedVar::Stack ||
          (derived(Op.Inputs[I]) && mixesAddress(Op.Opcode)))
        return;
      Note(Op.Inputs[I]);
    }
  }
  for (const MedCallInfo &Call : Func.CallInfos) {
    if (returnsAgain(Call, Image) || Call.Args.size() > Budget ||
        Call.StackArgumentOffsets.size() > Call.Args.size())
      return;
    Budget -= Call.Args.size();
    // An end offset alone does not say that a hole below it is passed.
    int64_t Next = 0;
    for (const auto Slot : Call.StackArgumentOffsets) {
      if (Slot != Next)
        return;
      Next += Layout.SlotBytes;
    }
    for (const MedVar &Arg : Call.Args) {
      if (Arg.Kind == MedVar::Stack)
        return;
      Note(Arg);
    }
  }
  const auto Relative =
      stackOffsetsRelativeToDefinition(Func, Values, Mask, Image.Arch, Format);
  for (size_t I = 0; I < Values.size(); ++I) {
    auto Offset = Relative[I];
    if (Offset) {
      if (*Offset > 0 || !llvm::isInt<32>(*Offset))
        return;
    } else {
      const auto Incoming = Entry.offset(Values[I]);
      if (!Incoming || *Incoming < *Before || !llvm::isInt<32>(*Incoming))
        return;
      Offset = *Incoming - *Before;
    }
    const auto [It, New] = Aligned.try_emplace(medValueKey(Values[I]), *Offset);
    if (!New && It->second != *Offset)
      return;
  }
  Reserved.clear();
  LowestStack = 0;
  if (Aligned.empty() || !collectReserved() ||
      Passed.size() != Func.CallInfos.size())
    return;
  for (const auto &[Call, Area] : Passed)
    if (Area.Stack >= 0 || Area.End > 0)
      return;
  // Reads of a passed word, even an unused reload, and accesses already
  // claimed by the prologue must not be hidden by the argument proof.
  for (const MedOp &Op : Block.Ops)
    if (!Op.Dead && (Op.Opcode == NdOp::LOAD ||
                     (Op.Opcode == NdOp::STORE && Op.PrologueSave)))
      if (const auto Slot = at(Op.Inputs[0]))
        touch(*Slot,
              Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size);
  if (!collectTouches() || Indexed)
    return;
  settleArgumentWords();
}

FrameRegions RegionFinder::settle() {
  // The catch handlers and cleanups of Microsoft C++ run in this frame, and
  // nothing here follows what they do with it.
  if (Func.ExceptionMetadata && Func.ExceptionMetadata->Cxx)
    return std::nullopt;
  if (Func.SkippedSSA || Func.AnalystStackFrame || Func.Blocks.empty() ||
      Func.EntryKind != StackEntryKind::Call ||
      (Func.IsVariadic && !hasHomeSlots()) || Func.RegistrationStates ||
      Func.RegistrationPhysicalFrame || Func.RegistrationSEH4PhysicalFrame ||
      !Func.EntryFrameWords.empty() ||
      privateFrameBias(Func, Image.Arch, Format) ||
      (Func.FrameSize <= 0 && Func.FrameHeadroom <= 0))
    return std::nullopt;
  readDecidedStackPointers(Func, Image.Arch);
  index();
  observe();
  if (!derives())
    return std::nullopt;
  if (simplifyAddresses()) {
    index();
    observe();
    if (!derives())
      return std::nullopt;
  }
  if (!collectReserved()) {
    settleRealignedArguments();
    return std::nullopt;
  }
  collectGuards();
  ByNumber = addressesByNumber();
  if (!collectTouches())
    return std::nullopt;
  // No instruction's displacement leads farther: such an access goes through
  // a number that is no address here.
  if (llvm::any_of(Touches,
                   [](const Touch &T) {
                     return !llvm::isInt<32>(T.Begin) ||
                            !llvm::isInt<32>(T.End);
                   }) ||
      pointsOutside())
    return std::nullopt;
  FrameObjects Objects;
  Objects.Regions = partition();
  llvm::sort(LowBits);
  for (auto [I, Region] : llvm::enumerate(Objects.Regions)) {
    const auto First = llvm::lower_bound(LowBits, Region.Begin);
    // At a shared boundary the address belongs to the following region.
    const bool IncludesEnd = I + 1 == Objects.Regions.size() ||
                             Objects.Regions[I + 1].Begin > Region.End;
    if (MovingLowBits ||
        (First != LowBits.end() &&
         (*First < Region.End || (*First == Region.End && IncludesEnd))))
      Region.BorrowAlignment =
          guaranteedEntryStackAlignment(Image.Arch, Format, Func.EntryKind);
  }
  Objects.Indexed = Indexed;
  Objects.ByNumber = ByNumber;
  Objects.ReturnsAgain =
      llvm::any_of(Func.CallInfos, [&](const MedCallInfo &Call) {
        return returnsAgain(Call, Image);
      });
  return Objects;
}

} // namespace

FrameRegions settleFrameRegions(
    MedFunc &Func, llvm::ArrayRef<LowBlock> Original, const BinaryImage &Image,
    const std::map<va_t, FrameByteRuns> &CallbackReads,
    llvm::ArrayRef<FrameBorrow> Borrows, const std::set<va_t> &UserPrototypes) {
  const auto Reads =
      frameReadsByCallbacks(Func, Image.abiFormat(), CallbackReads);
  return RegionFinder(Func, Original, Image, Reads, Borrows, UserPrototypes)
      .settle();
}

} // namespace neverd
