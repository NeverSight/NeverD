//===- UnsignedGuard.cpp - AArch64 unsigned guard proofs -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "UnsignedGuard.h"

#include "../LowStackOffsets.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/bit.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::aarch64 {
namespace {

using Operations = llvm::ArrayRef<LowOp>;
using RootQuery = llvm::function_ref<bool(va_t)>;

struct Comparison {
  NdVar Left;
  NdVar Right;
  Operations Prefix;
};

// Read the flags produced by the actual CMP, not an arbitrary subtraction
// in the vicinity. Temps from different instructions are independent.
std::optional<Comparison> comparison(Operations Ops) {
  if (Ops.size() < 6)
    return std::nullopt;
  const auto Cmp = Ops.take_back(6);
  const auto &Sub = Cmp[0];
  if (Sub.Opcode != NdOp::INT_SUB || !Sub.Output.isTemp() ||
      !Sub.Inputs[0].isReg() || Sub.Output.Size != Sub.Inputs[0].Size ||
      Cmp[1].Opcode != NdOp::INT_EQUAL ||
      Cmp[1].Output != NdVar::reg(a64reg::ZFLAG, 1) ||
      Cmp[1].Inputs[0] != Sub.Output || !Cmp[1].Inputs[1].isConst() ||
      Cmp[1].Inputs[1].Offset ||
      Cmp[2].Output != NdVar::reg(a64reg::NFLAG, 1) ||
      Cmp[3].Opcode != NdOp::INT_LESS || Cmp[3].Inputs[0] != Sub.Inputs[0] ||
      Cmp[3].Inputs[1] != Sub.Inputs[1] || Cmp[4].Opcode != NdOp::BOOL_NOT ||
      Cmp[4].Output != NdVar::reg(a64reg::CFLAG, 1) ||
      Cmp[4].Inputs[0] != Cmp[3].Output ||
      Cmp[5].Output != NdVar::reg(a64reg::VFLAG, 1) || Sub.Addr != Cmp[5].Addr)
    return std::nullopt;
  return Comparison{Sub.Inputs[0], Sub.Inputs[1], Ops.drop_back(6)};
}

struct UpperGuard {
  NdVar Index;
  uint64_t Maximum;
  Operations Prefix;
  bool OnTakenEdge;
};

bool writes(const LowOp &Op, NdVar Reg);

// Preserve both the compared value and NZCV, not just the register that
// happens to feed the final branch. Reject implicit effects here.
Operations beforeScheduledOps(Operations Ops, NdVar Index) {
  while (!Ops.empty()) {
    const auto &Op = Ops.back();
    if (Op.Output == NdVar::reg(a64reg::VFLAG, 1))
      return Ops;
    if (writes(Op, Index) || writes(Op, NdVar::reg(a64reg::CFLAG, 1)) ||
        writes(Op, NdVar::reg(a64reg::ZFLAG, 1)) || Op.Opcode == NdOp::CALL ||
        Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INTRINSIC)
      return {};
    Ops = Ops.drop_back();
  }
  return {};
}

std::optional<UpperGuard> upperGuard(const LowBlock &Block,
                                     const NdVar *Scheduled = nullptr) {
  Operations Ops(Block.Ops);
  if (Ops.size() < 8 || Ops.back().Opcode != NdOp::COND_BR ||
      !Ops.back().Inputs[0].isConst())
    return std::nullopt;
  const auto &Branch = Ops.back();
  const auto &Test = Ops[Ops.size() - 2];
  if (Test.Addr != Branch.Addr || Test.Output != Branch.Inputs[1])
    return std::nullopt;
  Ops = Ops.drop_back(2);
  const auto Carry = NdVar::reg(a64reg::CFLAG, 1);
  const auto Zero = NdVar::reg(a64reg::ZFLAG, 1);
  // B.HI: C && !Z. B.LS: Z || !C. B.HS: C. B.LO: !C.
  const bool HigherOrSame = Test.Opcode == NdOp::COPY;
  const bool Lower = Scheduled && Test.Opcode == NdOp::BOOL_NOT;
  const bool LowerOrSame = Test.Opcode == NdOp::BOOL_OR;
  if (Test.Inputs[0] != (LowerOrSame ? Zero : Carry))
    return std::nullopt;
  if (!HigherOrSame && !Lower) {
    if ((!LowerOrSame && Test.Opcode != NdOp::BOOL_AND) ||
        Ops.back().Addr != Branch.Addr || Ops.back().Opcode != NdOp::BOOL_NOT ||
        Ops.back().Inputs[0] != (LowerOrSame ? Carry : Zero) ||
        Ops.back().Output != Test.Inputs[1])
      return std::nullopt;
    Ops = Ops.drop_back();
  }
  // A scheduled register-offset store has no writeback and preserves NZCV.
  if (Scheduled)
    Ops = beforeScheduledOps(Ops, *Scheduled);
  else if (!Ops.empty() && !Ops.back().Output.Size &&
           lowAArch64AddressMemoryShapeIsValid(Ops.back()))
    Ops = Ops.drop_back();
  const auto Cmp = comparison(Ops);
  const bool Exclusive = HigherOrSame || Lower;
  if (!Cmp || !Cmp->Right.isConst() || (Exclusive && !Cmp->Right.Offset))
    return std::nullopt;
  return UpperGuard{Cmp->Left, Cmp->Right.Offset - Exclusive, Cmp->Prefix,
                    LowerOrSame || Lower};
}

bool clobbersRegisters(const LowOp &Op) {
  if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
    return true;
  if (Op.Opcode != NdOp::INTRINSIC)
    return false;
  return !lowAArch64AddressMemoryShapeIsValid(Op) &&
         !lowIntrinsicWritesOnlyItsOutput(Op) &&
         !(Op.NumInputs && Op.Inputs[0].isConst() &&
           Op.Inputs[0].Offset == static_cast<uint64_t>(Intrinsic::Msr));
}

bool writes(const LowOp &Op, NdVar Reg) {
  return Op.Output.isReg() && Op.Output.Offset < Reg.Offset + Reg.Size &&
         Op.Output.Offset + Op.Output.Size > Reg.Offset;
}

bool touchesStackPointer(const LowOp &Op) {
  return writes(Op, NdVar::reg(a64reg::SP, 8)) ||
         llvm::any_of(llvm::ArrayRef(Op.Inputs).take_front(Op.NumInputs),
                      [](const NdVar &V) {
                        return V.isReg() && V.Offset == a64reg::SP;
                      });
}

bool isRegisterReturn(const BinaryImage &Img, va_t PC, uint64_t Offset) {
  const auto *Word = Img.readVA(PC, 4);
  return Word && readLE<uint32_t>(Word) == (0xd65f0000u | ((Offset / 8) << 5));
}

// Skip the W write's explicit zero-extension to X. Stop on aliasing
// partial writes and calls: an unknown live-in never supplies a mask.
const LowOp *lastDefinition(Operations &Ops, NdVar Index) {
  while (!Ops.empty()) {
    const auto &Op = Ops.back();
    Ops = Ops.drop_back();
    if (clobbersRegisters(Op))
      return &Op;
    if (!writes(Op, Index))
      continue;
    if (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0] == Index &&
        Op.Output.Offset == Index.Offset)
      continue;
    return &Op;
  }
  return nullptr;
}

bool definesBound(const LowOp &Def, NdVar Index, uint64_t Maximum) {
  if (!Def.Output.isReg() || Def.Output.Offset != Index.Offset ||
      Def.Output.Size < Index.Size)
    return false;
  if (Def.Opcode == NdOp::COPY && Def.Inputs[0].isConst())
    return Def.Inputs[0].Offset <= Maximum;
  return Def.Opcode == NdOp::INT_AND && Def.Inputs[1].isConst() &&
         Def.Inputs[1].Offset <= Maximum;
}

bool spend(size_t &Work, size_t Amount) {
  if (Amount > Work) {
    Work = 0;
    return false;
  }
  Work -= Amount;
  return true;
}

uint32_t gprBit(NdVar V) {
  return V.isReg() && V.Offset <= a64reg::X30
             ? 1u << (V.Offset / kAddressMemoryPointerBytes)
             : 0;
}

// The CFG models branch alternatives but not a data-only replacement or
// an opaque callback. Record just the intervals a proof depends on. Check
// the physical records once per affected body, not once per instruction.
struct GuardPatches {
  const BinaryImage &Img;
  size_t &Work;
  NdVar Lane;
  NdVar Index{};
  llvm::SmallVector<std::pair<va_t, va_t>, 4> Ranges{};

  bool record(const LowBlock &B, va_t Origin = InvalidVA) {
    if (!Img.AArch64LinuxKernel)
      return true;
    const auto &K = *Img.AArch64LinuxKernel;
    const va_t Begin = Origin == InvalidVA ? B.StartAddr : Origin;
    va_t End = B.EndAddr;
    if (!spend(Work, 1 + 2 * Img.BytePatchRanges.size()) ||
        (K.AlternativeSites.empty() && !spend(Work, K.TableSize)))
      return false;
    if (!K.mayPatchInstructions(Img, Begin, End))
      return true;
    if (!K.TableSize || !spend(Work, 8 * Img.BytePatchRanges.size()) ||
        Img.hasBytePatchIn(K.TableStart, K.TableSize) ||
        Img.hasBytePatchIn(Begin, End - Begin) ||
        (Origin != InvalidVA &&
         K.mayPatchInstructions(Img, Origin, Origin + 4)))
      return false;
    // An active B/NOP selector already contributes both paths to the
    // graph. Do not read the physical table for a control-only block.
    if (B.Ops.size() >= 3 && B.Ops.back().Opcode == NdOp::COND_BR &&
        B.Ops.back().Addr + 4 == End) {
      const auto &Test = B.Ops[B.Ops.size() - 3];
      const auto Alts = aarch64LinuxAlternativesFrom(Img, End - 4);
      if (Test.Addr == End - 4 && Test.Opcode == NdOp::INTRINSIC &&
          Test.NumInputs == 2 && Test.Inputs[0].isConst() &&
          Test.Inputs[0].Offset ==
              unsigned(Intrinsic::A64_LinuxAlternativeApplied) &&
          !Alts.empty() && Alts.front().Site == Test.Addr &&
          Alts.front().DirectTarget != InvalidVA &&
          aarch64LinuxAlternativeIsCurrent(Img, Alts.front())) {
        End -= 4;
        if (Begin == End || !K.mayPatchInstructions(Img, Begin, End))
          return true;
      }
    }
    Ranges.emplace_back(Begin, End);
    return true;
  }

  using LiveGPRs = llvm::SmallDenseMap<va_t, uint32_t, 16>;
  enum class Scope { Guard, PrivateSave, SavedLink };
  bool unchanged(Scope Proof = Scope::Guard,
                 const LiveGPRs *LiveAfter = nullptr) const {
    if (Ranges.empty())
      return true;
    const auto &K = *Img.AArch64LinuxKernel;
    auto [First, End] = Ranges.front();
    for (const auto &[A, B] : Ranges) {
      First = std::min(First, A);
      End = std::max(End, B);
    }
    // Charge the physical record pass in words before scanning or
    // allocating. Ranges can be disjoint, so ignore records in the gaps.
    if (!spend(Work, K.TableSize / 4) || !spend(Work, (End - First) / 4))
      return false;
    const auto Records = aarch64LinuxPhysicalPatches(Img, First, End);
    if (!Records)
      return false;
    if (Records->empty())
      return LiveAfter && K.AlternativeSites.empty();
    Decoder Dec;
    if (!Dec.init(Arch::AArch64))
      return false;
    Dec.setStrict(true);
    std::vector<LowOp> Ops;
    const auto Safe = [&](va_t Addr, va_t Site) {
      DecodedInsn DI{};
      const auto *Code = Img.readVA(Addr, 4);
      if (!Code || Img.UnappliedCodeRelocations.contains(Addr) ||
          Dec.decodeOne(Code, 4, Addr, DI) != 4)
        return false;
      Ops.clear();
      Dec.liftToLow(DI, Ops);
      if (Ops.empty() || !spend(Work, 1 + Ops.size()))
        return false;
      for (const auto &Op : Ops) {
        if (Op.Opcode == NdOp::NOP)
          continue;
        if (Proof == Scope::SavedLink && touchesStackPointer(Op))
          return false;
        if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
            Op.Inputs[0].isConst()) {
          const auto ID = static_cast<Intrinsic>(Op.Inputs[0].Offset);
          if (ID == Intrinsic::Dsb || ID == Intrinsic::Dmb ||
              ID == Intrinsic::Isb)
            continue;
          // Cache maintenance may replace a system register read with
          // an ordinary load. For a saved link, both arms must write
          // only unrelated GPRs; neither arm may update the base.
          if (Proof == Scope::SavedLink && Op.Output.isReg() &&
              Op.Output.Offset < a64reg::X29 && !writes(Op, Lane) &&
              (ID == Intrinsic::Mrs || lowAArch64AddressLoadShapeIsValid(Op)))
            continue;
        }
        // A private-slot proof also depends on address arithmetic. A
        // register-only dispatch instead checks the original word's live
        // outputs in both arms. Physical records are fully inside [First,End).
        const bool Needed =
            !LiveAfter ? writes(Op, Lane) || writes(Op, Index)
                       : (LiveAfter->lookup(Site) & gprBit(Op.Output)) != 0;
        if (Proof == Scope::PrivateSave ||
            (Op.Output.isReg() &&
             (Op.Output.Offset >= a64reg::X29 || Needed)) ||
            (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ZEXT &&
             Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB &&
             Op.Opcode != NdOp::INT_AND && Op.Opcode != NdOp::INT_OR &&
             Op.Opcode != NdOp::INT_XOR &&
             (!LiveAfter || Op.Opcode != NdOp::STORE)))
          return false;
      }
      return true;
    };
    for (const auto &P : *Records) {
      if (!spend(Work, 1 + Ranges.size() + Img.BytePatchRanges.size()))
        return false;
      if (!P.Size || llvm::none_of(Ranges, [&](const auto &R) {
            return P.Site < R.second && P.Site + P.Size > R.first;
          }))
        continue;
      const auto [Callback, Extent] = K.NopCallback;
      if (P.Callback && (!(P.Capability & kAArch64LinuxAlternativeCallback) ||
                         Callback != P.Replacement || Extent < 4 ||
                         !Img.readVA(Callback, Extent)))
        return false;
      if (Img.hasBytePatchIn(P.Replacement, P.Callback ? Extent : P.Size))
        return false;
      for (unsigned I = 0; I < P.Size; I += 4)
        if (!Safe(P.Site + I, P.Site + I) ||
            (!P.Callback && !Safe(P.Replacement + I, P.Site + I)))
          return false;
    }
    return true;
  }
};

bool boundedPaths(const BinaryImage &Img, const LowFunc &Func,
                  const LowBlock &Block, const UpperGuard &Guard,
                  RootQuery IsRoot, size_t &Work) {
  llvm::SmallVector<const LowBlock *, 8> Pending{&Block};
  llvm::SmallDenseSet<int, 8> Seen;
  GuardPatches Patches{Img, Work, Guard.Index};
  bool HasSource = false;
  while (!Pending.empty()) {
    const auto *Current = Pending.pop_back_val();
    if (!Seen.insert(Current->Id).second)
      continue;
    Operations Ops =
        Current == &Block ? Guard.Prefix : Operations(Current->Ops);
    if (!spend(Work, 1 + Ops.size() + Current->Preds.size()))
      return false;
    if (const auto *Def = lastDefinition(Ops, Guard.Index)) {
      if (!definesBound(*Def, Guard.Index, Guard.Maximum) ||
          !Patches.record(*Current, Def->Addr))
        return false;
      HasSource = true;
      continue;
    }
    if (!Patches.record(*Current) || Current->Preds.empty() ||
        !Current->ExceptionalPreds.empty() || IsRoot(Current->StartAddr))
      return false;
    for (int Id : Current->Preds) {
      const auto &Pred = Func.Blocks[Id];
      // A guard on X also bounds W, but not conversely.
      if (&Pred != &Block && Pred.Succs.size() == 2)
        if (const auto Prior = upperGuard(Pred);
            Prior && Prior->Index.Offset == Guard.Index.Offset &&
            Prior->Index.Size >= Guard.Index.Size &&
            Prior->Maximum <= Guard.Maximum &&
            (Prior->OnTakenEdge ? Pred.Ops.back().Inputs[0].Offset
                                : Pred.EndAddr) == Current->StartAddr) {
          if (!Patches.record(Pred, Pred.Ops[Prior->Prefix.size()].Addr))
            return false;
          HasSource = true;
          continue;
        }
      Pending.push_back(&Pred);
    }
  }
  return HasSource && Patches.unchanged();
}

bool increment(const LowOp *Op, NdVar Reg) {
  return Op && Op->Opcode == NdOp::INT_ADD && Op->Output == Reg &&
         Op->Inputs[0] == Reg && Op->Inputs[1].isConst() &&
         Op->Inputs[1].Offset == 1;
}

// i = 0; n = (input & mask) + 1; do { ... } while (++i != n).
// Walking back from the latch must close at this very header. Prove that
// neither operand changes on *any* case path, including indirect edges.
bool countedLoop(const BinaryImage &Img, const LowFunc &Func,
                 const LowBlock &Block, const UpperGuard &Guard,
                 RootQuery IsRoot, size_t &Work) {
  const auto Index = Guard.Index;
  if (!Guard.Prefix.empty() || Block.Preds.size() != 2 ||
      !Block.ExceptionalPreds.empty() || IsRoot(Block.StartAddr) ||
      Index.Size != 4 || Guard.Maximum >= UINT32_MAX)
    return false;
  const LowBlock *Latch = &Func.Blocks[Block.Preds[0]];
  const LowBlock *Init = &Func.Blocks[Block.Preds[1]];
  if (Latch->EndAddr != Block.StartAddr)
    std::swap(Latch, Init);
  if (Latch->EndAddr != Block.StartAddr || Latch->Succs.size() != 2 ||
      !spend(Work, 2 * Init->Ops.size() + Latch->Ops.size() + 1))
    return false;
  Operations Ops(Latch->Ops);
  if (Ops.size() < 8 || Ops.back().Opcode != NdOp::COND_BR ||
      Ops[Ops.size() - 2].Opcode != NdOp::COPY ||
      Ops[Ops.size() - 2].Inputs[0] != NdVar::reg(a64reg::ZFLAG, 1) ||
      Ops[Ops.size() - 2].Output != Ops.back().Inputs[1] ||
      Ops[Ops.size() - 2].Addr != Ops.back().Addr)
    return false;
  const auto Cmp = comparison(Ops.drop_back(2));
  if (!Cmp || Cmp->Right != Index || Cmp->Left == Index ||
      Cmp->Left.Size != Index.Size)
    return false;
  const auto Count = Cmp->Left;
  Operations Body = Cmp->Prefix;
  const auto *Step = lastDefinition(Body, Index);
  if (!increment(Step, Index))
    return false;
  Operations InitOps(Init->Ops);
  const auto *Zero = lastDefinition(InitOps, Index);
  if (!Zero || !definesBound(*Zero, Index, 0))
    return false;
  InitOps = Init->Ops;
  if (!increment(lastDefinition(InitOps, Count), Count))
    return false;
  const auto *Mask = lastDefinition(InitOps, Count);
  if (!Mask || !definesBound(*Mask, Count, Guard.Maximum))
    return false;
  GuardPatches Patches{Img, Work, Index, Count};
  if (!Patches.record(*Init, std::min(Zero->Addr, Mask->Addr)) ||
      !Patches.record(Block))
    return false;
  llvm::SmallVector<const LowBlock *, 8> Pending{Latch};
  llvm::SmallDenseSet<int, 8> Seen;
  bool Closed = false;
  while (!Pending.empty()) {
    const auto *Current = Pending.pop_back_val();
    if (Current == &Block) {
      Closed = true;
      continue;
    }
    if (!Seen.insert(Current->Id).second)
      continue;
    if (!spend(Work, 1 + Current->Ops.size() + Current->Preds.size()) ||
        Current->Preds.empty() || !Current->ExceptionalPreds.empty() ||
        IsRoot(Current->StartAddr) || !Patches.record(*Current))
      return false;
    for (const auto &Op :
         Current == Latch ? Cmp->Prefix : Operations(Current->Ops)) {
      if (clobbersRegisters(Op) || writes(Op, Count))
        return false;
      if (writes(Op, Index) && &Op != Step &&
          !(Op.Addr == Step->Addr && Op.Opcode == NdOp::INT_ZEXT &&
            Op.Inputs[0] == Index && Op.Output.Offset == Index.Offset))
        return false;
    }
    for (int Id : Current->Preds)
      Pending.push_back(&Func.Blocks[Id]);
  }
  return Closed && Patches.unchanged();
}

// The argument proof follows only GPR copies and their actual last
// definitions. Direct AAPCS64 calls preserve x19-x29, not an arbitrary
// register that happened to contain an argument before the call.
bool destroysInput(const LowOp &Op, NdVar Lane) {
  if (Op.Opcode == NdOp::CALL && Op.Inputs[0].isConst() &&
      Lane.Offset >= a64reg::X19 && Lane.Offset <= a64reg::X29)
    return false;
  if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs && Op.Inputs[0].isConst()) {
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
    if (Id == Intrinsic::Dmb || Id == Intrinsic::Dsb || Id == Intrinsic::Isb ||
        Id == Intrinsic::Pacia || Id == Intrinsic::Pacib ||
        lowIntrinsicHasOnlyValueEffects(Op))
      return false;
  }
  return clobbersRegisters(Op);
}

// A direct kernel BL need not obey the C ABI. For a biased index spanning
// calls, prove the whole X register survives: either the closed helper tree
// never writes it, or the callee saves it in its private frame on entry and
// reloads that exact slot at every ordinary return. Never recurse into CFG
// proofs with a fresh allowance.
struct GuardCallees {
  const BinaryImage &Img;
  CallerLift Lift;
  const ExecutableCodeOwnerIndex *Owners;
  NdVar Reg;
  size_t &Work;
  va_t StacklessCaller = InvalidVA;
  llvm::SmallDenseMap<va_t, bool, 8> Known{};

  bool ordinary(va_t Target) const {
    const auto &ABIs = Img.AArch64LinuxKernel->RoutineABIs;
    const auto I = ABIs.find(Target);
    return I == ABIs.end() ||
           (!aarch64LinuxHasPhysicalEntry(I->second) &&
            I->second != AArch64LinuxRoutineABI::TaskContextSwitch &&
            I->second != AArch64LinuxRoutineABI::SuspendEnter);
  }

  static bool explicitEffects(const LowOp &Op) {
    if (Op.Opcode != NdOp::INTRINSIC)
      return Op.Opcode != NdOp::INDIR_CALL && Op.Opcode != NdOp::INDIR_BR;
    if (!Op.NumInputs || !Op.Inputs[0].isConst())
      return false;
    switch (static_cast<Intrinsic>(Op.Inputs[0].Offset)) {
    case Intrinsic::Dmb:
    case Intrinsic::Dsb:
    case Intrinsic::Isb:
    case Intrinsic::Dc:
    case Intrinsic::Msr:
    case Intrinsic::Pacia:
    case Intrinsic::Pacib:
    case Intrinsic::Autia:
    case Intrinsic::Autib:
    case Intrinsic::A64_LinuxAlternativeApplied:
    case Intrinsic::A64_LinuxFaultLoad:
    case Intrinsic::A64_MopsSetP:
      return true;
    default:
      return !clobbersRegisters(Op) || lowIntrinsicHasOnlyValueEffects(Op);
    }
  }

  static std::optional<int64_t> slot(const StackOffsetState &State,
                                     NdVar Address) {
    const auto It = State.find({Address.Space, Address.Offset, Address.Size});
    if (It == State.end() || It->second.Base || It->second.Lo != It->second.Hi)
      return std::nullopt;
    return It->second.Lo;
  }

  bool restores(const LowFunc &Body) const {
    const auto &Entry = Body.Blocks.front();
    if (Entry.StartAddr != Body.Entry || !Entry.Preds.empty())
      return false;
    StackFrameModel Model(Img, Body.Entry);
    Model.CallsKeepStackPointer = true;
    StackOffsetState Initial{{Model.StackPointer, {0, 0, 0}}};
    auto State = Initial;
    const LowOp *Save = nullptr;
    std::optional<int64_t> Slot;
    for (const auto &Op : Entry.Ops) {
      if (writes(Op, Reg) || Op.Opcode == NdOp::CALL)
        return false;
      if (Op.Opcode == NdOp::STORE && Op.Inputs[1] == Reg &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        Save = &Op;
        Slot = slot(State, Op.Inputs[0]);
        break;
      }
      transferStackOffsets(Model, Op, State);
    }
    if (!Slot || *Slot > -8 || *Slot % 8)
      return false;

    // A cold, non-returning diagnostic may materialize SP to report it.
    // Only instructions reaching a return can affect the resumed caller.
    llvm::SmallBitVector Returning(Body.Blocks.size());
    llvm::SmallVector<int, 8> Pending;
    for (const auto &B : Body.Blocks)
      if (!B.Ops.empty() && B.Ops.back().Opcode == NdOp::RETURN)
        Pending.push_back(B.Id);
    while (!Pending.empty()) {
      const auto Id = Pending.pop_back_val();
      if (Returning.test(Id))
        continue;
      Returning.set(Id);
      const auto &Preds = Body.Blocks[Id].Preds;
      Pending.append(Preds.begin(), Preds.end());
    }
    if (!Returning.test(Entry.Id))
      return false;
    std::vector<std::optional<StackOffsetState>> In(Body.Blocks.size());
    In.front() = std::move(Initial);
    solveStackOffsets(Model, Body, In);
    for (const auto &B : Body.Blocks) {
      if (!Returning.test(B.Id))
        continue;
      if (!In[B.Id] || !B.ExceptionalPreds.empty())
        return false;
      State = *In[B.Id];
      bool Restored = false;
      const LowOp *Load = nullptr;
      for (const auto &Op : B.Ops) {
        if (Op.Opcode == NdOp::CALL) {
          // Only an unexposed, still allocated slot is private to the
          // callee. A helper called on a switched stack is not evidence.
          auto SP = State.find(Model.StackPointer);
          if (SP == State.end() || SP->second.Base || SP->second.Hi > *Slot ||
              !Op.Inputs[0].isConst() || !ordinary(Op.Inputs[0].Offset) ||
              !Img.hasFunctionSymbolAt(Op.Inputs[0].Offset, Owners, false))
            return false;
          Restored = false;
        } else if (Op.Opcode == NdOp::RETURN) {
          if (!Restored || slot(State, NdVar::reg(a64reg::SP, 8)) != 0)
            return false;
        } else if (Op.Opcode == NdOp::LOAD && Op.Output.Size == 8 &&
                   Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
                   slot(State, Op.Inputs[0]) == Slot) {
          Load = &Op;
        } else if (Op.Opcode == NdOp::INTRINSIC) {
          if (lowIntrinsicMemoryOperands(Op).Address ||
              Op.Inputs[0].Offset == unsigned(Intrinsic::A64_MopsSetP))
            return false;
        } else if (&Op != Save &&
                   mayWriteOwnReturnSlot(Model, Op, State, *Slot)) {
          return false;
        }
        if (writes(Op, Reg))
          Restored = Load && Load->Addr == Op.Addr && Op.Output == Reg &&
                     (&Op == Load || (Op.Opcode == NdOp::COPY &&
                                      Op.Inputs[0] == Load->Output));
        transferStackOffsets(Model, Op, State);
        if (Op.Output.isReg() && Op.Output.Offset < a64reg::X29 &&
            slot(State, Op.Output))
          return false;
      }
    }
    return true;
  }

  bool preserves(va_t Target, unsigned Depth = 0) {
    if (!Lift || Depth > limits::kMaxCFGCallRegisterProofDepth ||
        !spend(Work, 1))
      return false;
    if (const auto It = Known.find(Target); It != Known.end())
      return It->second;
    if (Known.size() >= limits::kMaxCFGCallRegisterProofFunctions ||
        !ordinary(Target) || !Img.hasExecutableCodeOwnerAt(Target, Owners))
      return false;
    Known.try_emplace(Target, false);
    const bool Stackless = StacklessCaller != InvalidVA;
    const auto End = Img.getFunctionMetadataEnd(Target, Owners);
    auto Size = End == InvalidVA ? 0 : End - Target;
    // An immediately preceding private helper can lack an FDE. The next
    // entry only bounds the cost of the proof; require the actual body
    // to cover the interval and return before it.
    const bool Adjacent = !Size && Stackless && Target < StacklessCaller &&
                          Img.AArch64LinuxKernel->hasEmbeddedTextStart(Target);
    if (Adjacent)
      Size = StacklessCaller - Target;
    if (!Size) {
      if (!isRegisterReturn(Img, Target, a64reg::X30))
        return false;
      Size = 4;
    }
    if (Size > limits::kMaxCFGCallRegisterProofBytes ||
        Img.hasBytePatchIn(Target, Size) || !spend(Work, Size))
      return false;
    const auto Body = Lift(Target);
    if (Body.Blocks.empty() || Body.AnalysisOnly ||
        !Body.hasCompleteLiftCoverage() ||
        !Body.UnsafeIndirectBranchAddresses.empty())
      return false;
    GuardPatches Patches{Img, Work, Reg};
    bool Returns = false, Written = false;
    llvm::SmallVector<va_t, 4> Calls;
    va_t Next = Target;
    for (const auto &B : Body.Blocks) {
      if (!spend(Work, 1 + B.Ops.size()) || !Patches.record(B))
        return false;
      if (Stackless) {
        if (B.StartAddr < Target || B.EndAddr - Target > Size ||
            B.Ops.empty() || !B.ExceptionalPreds.empty() ||
            !B.ExceptionalSuccs.empty())
          return false;
        if (B.Succs.empty() &&
            (B.Ops.back().Opcode != NdOp::RETURN ||
             !isRegisterReturn(Img, B.Ops.back().Addr, a64reg::X30)))
          return false;
        if (Adjacent) {
          if (B.StartAddr != Next || B.EndAddr <= Next ||
              (B.EndAddr == StacklessCaller && !B.Succs.empty()))
            return false;
          Next = B.EndAddr;
        }
      }
      for (const auto &Op : B.Ops) {
        if (!explicitEffects(Op))
          return false;
        Written |= writes(Op, Reg);
        // Before stack setup a BL must return to its own continuation.
        // Accept only leaf helpers that leave both links untouched.
        if (Stackless &&
            (Written || Op.Opcode == NdOp::CALL || touchesStackPointer(Op) ||
             writes(Op, NdVar::reg(a64reg::X30, 8))))
          return false;
        Returns |= Op.Opcode == NdOp::RETURN;
        if (Op.Opcode == NdOp::CALL) {
          if (!Op.Inputs[0].isConst())
            return false;
          Calls.push_back(Op.Inputs[0].Offset);
        }
      }
    }
    auto Proof = GuardPatches::Scope::Guard;
    if (Written)
      Proof = GuardPatches::Scope::PrivateSave;
    else if (Stackless)
      Proof = GuardPatches::Scope::SavedLink;
    if ((Adjacent && Next != StacklessCaller) || !Returns ||
        !Patches.unchanged(Proof) ||
        (Written ? !restores(Body) : !llvm::all_of(Calls, [&](va_t C) {
          return preserves(C, Depth + 1);
        })))
      return false;
    Known[Target] = true;
    return true;
  }
};

struct WordBounds {
  uint32_t Min = 0, Max = UINT32_MAX;
  va_t Origin = InvalidVA; // First instruction supporting this edge bound.
};

// Bounds valid on exactly one incoming edge. The compare may be separated
// from its conditional branch by instructions scheduling unrelated values.
WordBounds incomingBounds(const LowBlock &Pred, va_t To, NdVar Lane) {
  Operations Ops(Pred.Ops);
  if (Pred.Succs.size() != 2 || Ops.size() < 7 ||
      Ops.back().Opcode != NdOp::COND_BR || !Ops.back().Inputs[0].isConst())
    return {};
  const auto &Branch = Ops.back();
  const bool Taken = Branch.Inputs[0].Offset == To;
  if (Taken == (Pred.EndAddr == To))
    return {};
  if (const auto G = upperGuard(Pred, &Lane);
      G && G->Index == Lane && G->Maximum < UINT32_MAX) {
    const auto Last = static_cast<uint32_t>(G->Maximum);
    const va_t Origin = Pred.Ops[G->Prefix.size()].Addr;
    return Taken == G->OnTakenEdge ? WordBounds{0, Last, Origin}
                                   : WordBounds{Last + 1, UINT32_MAX, Origin};
  }

  const auto &Test = Ops[Ops.size() - 2];
  if (Test.Addr != Branch.Addr || Test.Output != Branch.Inputs[1] ||
      (Test.Opcode != NdOp::BOOL_NOT && Test.Opcode != NdOp::COPY))
    return {};
  const bool Set = Taken == (Test.Opcode == NdOp::COPY);
  Ops = beforeScheduledOps(Ops.drop_back(2), Lane);
  if (Ops.size() < 5)
    return {};
  const auto Flags = Ops.take_back(5);
  if (Flags.front().Addr != Flags.back().Addr)
    return {};
  const auto &First = Flags.front();
  const auto &Zero = Flags[1];
  // TST Wn,#mask; B.NE. Any selected nonzero bit excludes zero.
  if (!Set && Test.Inputs[0] == NdVar::reg(a64reg::ZFLAG, 1) &&
      First.Opcode == NdOp::INT_AND && First.Inputs[0] == Lane &&
      First.Inputs[1].isConst() && Zero.Opcode == NdOp::INT_EQUAL &&
      Zero.Output == Test.Inputs[0] && Zero.Inputs[0] == First.Output &&
      Zero.Inputs[1].isConst() && !Zero.Inputs[1].Offset)
    return {1, UINT32_MAX, First.Addr};

  // SUB Wt,Wn,#bias; CMN Wt,#count; B.HS. The carry proves
  // (uint32_t)(Wn-bias) >= 2^32-count, i.e. [bias-count,bias).
  const auto &Carry = Flags[3];
  if (!Set || Test.Inputs[0] != NdVar::reg(a64reg::CFLAG, 1) ||
      Carry.Output != Test.Inputs[0] || Carry.Opcode != NdOp::INT_CARRY ||
      !Carry.Inputs[0].isReg() || Carry.Inputs[0].Size != 4 ||
      Carry.Inputs[0] == Lane || !Carry.Inputs[1].isConst())
    return {};
  Ops = Ops.drop_back(5);
  const auto *Sub = lastDefinition(Ops, Carry.Inputs[0]);
  if (!Sub || Sub->Opcode != NdOp::INT_SUB || Sub->Output != Carry.Inputs[0] ||
      Sub->Inputs[0] != Lane || !Sub->Inputs[1].isConst() ||
      Sub->Addr + 4 != First.Addr)
    return {};
  const auto Bias = Sub->Inputs[1].Offset, Count = Carry.Inputs[1].Offset;
  if (!Count || Count > Bias || Bias > UINT32_MAX)
    return {};
  return {static_cast<uint32_t>(Bias - Count), static_cast<uint32_t>(Bias - 1),
          Sub->Addr};
}

// A one-based switch tests (uint32_t)(value - bias) <= maximum. An upper
// bound alone does not exclude underflow. Discharge both obligations on
// every path, translating them back across fixed decrements without wrap.
bool biasedWordGuard(const BinaryImage &Img, const LowFunc &F,
                     const LowBlock &Block, const UpperGuard &Guard,
                     CallerLift Lift, const ExecutableCodeOwnerIndex *Owners,
                     RootQuery IsRoot, size_t &Work) {
  if (Guard.Index.Size != 4 || Guard.Maximum >= UINT32_MAX ||
      !spend(Work, Guard.Prefix.size()))
    return false;
  Operations Before = Guard.Prefix;
  const auto *Def = lastDefinition(Before, Guard.Index);
  if (!Def || Def->Opcode != NdOp::INT_SUB || Def->Output != Guard.Index ||
      !Def->Inputs[0].isReg() || Def->Inputs[0].Size != 4 ||
      !Def->Inputs[1].isConst() || !Def->Inputs[1].Offset ||
      Def->Inputs[1].Offset > UINT32_MAX - Guard.Maximum)
    return false;
  const auto Lane = Def->Inputs[0];
  GuardCallees Callees{Img, Lift, Owners, NdVar::reg(Lane.Offset, 8), Work};
  GuardPatches Patches{Img, Work, Lane, Guard.Index};
  const auto Bias = static_cast<uint32_t>(Def->Inputs[1].Offset);
  struct Requirement {
    const LowBlock *Block;
    WordBounds Range;
  };
  llvm::SmallVector<Requirement, 8> Pending{
      {&Block, {Bias, static_cast<uint32_t>(Bias + Guard.Maximum)}}};
  llvm::SmallDenseMap<int, WordBounds, 8> Seen;
  bool Proved = false;
  while (!Pending.empty()) {
    auto [B, Need] = Pending.pop_back_val();
    const auto [It, Inserted] = Seen.try_emplace(B->Id, Need);
    if (!Inserted) {
      if (Need.Min > It->second.Min || Need.Max < It->second.Max)
        return false;
      continue;
    }
    const Operations Ops = B == &Block ? Before : Operations(B->Ops);
    if (B->Preds.empty() || !B->ExceptionalPreds.empty() ||
        IsRoot(B->StartAddr) || !Patches.record(*B) ||
        !spend(Work, 1 + Ops.size() + B->Preds.size()))
      return false;
    for (const auto &Op : llvm::reverse(Ops)) {
      if (destroysInput(Op, Lane) ||
          (Op.Opcode == NdOp::CALL && !Callees.preserves(Op.Inputs[0].Offset)))
        return false;
      if (!writes(Op, Lane))
        continue;
      if (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0] == Lane &&
          Op.Output.Offset == Lane.Offset)
        continue;
      if (Op.Opcode != NdOp::INT_SUB || Op.Output != Lane ||
          Op.Inputs[0] != Lane || !Op.Inputs[1].isConst() ||
          Op.Inputs[1].Offset > UINT32_MAX - Need.Min)
        return false;
      Need.Min += Op.Inputs[1].Offset;
      Need.Max = std::min<uint64_t>(UINT32_MAX, Need.Max + Op.Inputs[1].Offset);
    }
    for (int Id : B->Preds) {
      const auto &Pred = F.Blocks[Id];
      if (&Pred == &Block || !spend(Work, 1 + Pred.Ops.size()))
        return false;
      const auto Bound = incomingBounds(Pred, B->StartAddr, Lane);
      WordBounds Remaining = Need;
      if (Bound.Min >= Need.Min)
        Remaining.Min = 0;
      if (Bound.Max <= Need.Max)
        Remaining.Max = UINT32_MAX;
      if ((Remaining.Min != Need.Min || Remaining.Max != Need.Max) &&
          !Patches.record(Pred, Bound.Origin))
        return false;
      if (Remaining.Min || Remaining.Max != UINT32_MAX)
        Pending.push_back({&Pred, Remaining});
      else
        Proved = true;
    }
  }
  return Proved && Patches.unchanged();
}

struct Source {
  const LowBlock *Block;
  const LowOp *Def; // null only for a live-in
  NdVar Lane;
};

// The guard's scalar work allowance includes any physical alternative
// walk needed for a directly supplied image without a loader-built index.
bool fixedCallerRange(KernelCallerInputs *Fixed, va_t Entry, va_t Begin,
                      va_t End, size_t &Work) {
  if (!Fixed)
    return true;
  const auto &Img = Fixed->Img;
  const auto &K = *Img.AArch64LinuxKernel;
  if (Begin >= End || !spend(Work, (End - Begin) / 4) ||
      !spend(Work, 1 + 2 * Img.BytePatchRanges.size()) ||
      (K.AlternativeSites.empty() && !spend(Work, K.TableSize)) ||
      K.mayPatchInstructions(Img, Begin, End))
    return false;
  for (va_t PC = Begin; PC < End; PC += 4)
    if (PC != Entry)
      Fixed->Sites.insert(PC);
  return true;
}

// Follow all predecessors, including loop latches. A backedge must not
// bypass a definition, substitute another lane, or import a second root.
std::optional<Source> source(const LowFunc &F, const LowBlock &Block,
                             Operations Prefix, NdVar Lane, RootQuery IsRoot,
                             size_t &Work,
                             KernelCallerInputs *Fixed = nullptr) {
  if (!Lane.isReg() || Lane.Offset > a64reg::X29)
    return std::nullopt;
  llvm::SmallVector<std::pair<const LowBlock *, NdVar>, 8> Todo{{&Block, Lane}};
  llvm::SmallDenseSet<std::pair<int, uint64_t>, 8> Seen;
  std::optional<Source> Result;
  bool First = true;
  while (!Todo.empty()) {
    auto [B, R] = Todo.pop_back_val();
    if (!First && !Seen.insert({B->Id, R.Offset}).second)
      continue;
    Operations Ops = First ? Prefix : Operations(B->Ops);
    First = false;
    if (!spend(Work, 1 + Ops.size() + B->Preds.size()))
      return std::nullopt;
    const LowOp *Def = nullptr;
    for (const auto &Op : llvm::reverse(Ops)) {
      if (destroysInput(Op, R))
        return std::nullopt;
      if (!writes(Op, R))
        continue;
      if (Op.Output.Offset != R.Offset || Op.Output.Size < R.Size)
        return std::nullopt;
      if (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0] == R)
        continue;
      if (Op.Opcode == NdOp::COPY && Op.Inputs[0].isReg() &&
          Op.Inputs[0].Offset <= a64reg::X29 && Op.Inputs[0].Size >= R.Size) {
        R.Offset = Op.Inputs[0].Offset;
        continue;
      }
      Def = &Op;
      break;
    }
    // Only the producer and the path using its value need to be fixed.
    // An unrelated patch before the defining AND does not change the mask.
    if (!fixedCallerRange(Fixed, F.Entry, Def ? Def->Addr : B->StartAddr,
                          B->EndAddr, Work))
      return std::nullopt;
    if (!Def) {
      if (!B->ExceptionalPreds.empty())
        return std::nullopt;
      if (B->StartAddr != F.Entry) {
        if (IsRoot(B->StartAddr) || B->Preds.empty())
          return std::nullopt;
        for (int P : B->Preds) {
          if (Fixed)
            Fixed->LocalEdges.insert({F.Blocks[P].EndAddr - 4, B->StartAddr});
          Todo.emplace_back(&F.Blocks[P], R);
        }
        continue;
      }
      if (!B->Preds.empty() || R.Offset > a64reg::X7)
        return std::nullopt;
    }
    if (Result && (Result->Def != Def || Result->Lane != R))
      return std::nullopt;
    Result = Source{B, Def, R};
  }
  return Result;
}

// ANDS bits, masked, other; B.EQ exit; RBIT tmp, bits; CLZ index, tmp.
// On the nonzero edge CLZ(RBIT(bits)) is a set-bit position of the
// reaching mask, never the input width. Retain holes in sparse masks.
std::optional<uint64_t> bitPositions(const LowFunc &F, const Source &Index,
                                     RootQuery IsRoot, size_t &Work,
                                     KernelCallerInputs *Fixed) {
  const LowBlock &B = *Index.Block;
  if (B.Preds.size() != 1 || !B.ExceptionalPreds.empty() ||
      B.StartAddr == F.Entry || IsRoot(B.StartAddr) || B.Ops.size() < 2 ||
      Index.Def != &B.Ops[1] || Index.Def->Opcode != NdOp::LZCOUNT)
    return std::nullopt;
  const auto &Rev = B.Ops.front();
  if (Rev.Opcode != NdOp::INTRINSIC || Rev.NumInputs != 2 ||
      Rev.Inputs[0] !=
          NdVar::cst(static_cast<uint64_t>(Intrinsic::A64_Rbit), 2) ||
      Rev.Output != Index.Def->Inputs[0] || Rev.Output.Size != 8)
    return std::nullopt;
  const auto &P = F.Blocks[B.Preds.front()];
  if (P.Succs.size() != 2 || P.EndAddr != B.StartAddr || P.Ops.size() < 7)
    return std::nullopt;
  const auto Test = Operations(P.Ops).take_back(7);
  const auto &And = Test.front();
  if (And.Opcode != NdOp::INT_AND || And.Output != Rev.Inputs[1] ||
      And.Output.Size != 8 || Test[1].Opcode != NdOp::INT_EQUAL ||
      Test[1].Inputs[0] != And.Output || !Test[1].Inputs[1].isConst() ||
      Test[1].Inputs[1].Offset ||
      Test[1].Output != NdVar::reg(a64reg::ZFLAG, 1) ||
      Test[4].Addr != And.Addr || Test[5].Opcode != NdOp::COPY ||
      Test[5].Inputs[0] != Test[1].Output || Test[6].Opcode != NdOp::COND_BR ||
      Test[6].Addr != Test[5].Addr || Test[6].Inputs[1] != Test[5].Output)
    return std::nullopt;
  if (!fixedCallerRange(Fixed, F.Entry, And.Addr, Index.Def->Addr + 4, Work))
    return std::nullopt;
  for (NdVar R : {And.Inputs[0], And.Inputs[1]}) {
    const auto S =
        source(F, P, Operations(P.Ops).drop_back(7), R, IsRoot, Work, Fixed);
    if (S && S->Def && S->Def->Opcode == NdOp::INT_AND &&
        S->Def->Inputs[1].isConst() && S->Def->Inputs[1].Offset)
      return S->Def->Inputs[1].Offset;
  }
  return std::nullopt;
}

using Values = llvm::SmallDenseSet<uint32_t, 8>;
bool callInputs(const BinaryImage &Img, va_t Entry, NdVar Argument,
                CallerLift Lift, RootQuery IsRoot, size_t &Work, Values &Inputs,
                KernelCallerInputs *Fixed = nullptr) {
  if (Argument.Size != 4 || Argument.Offset > a64reg::X7)
    return false;
  return visitKernelCalls(
             Img, Entry, Lift,
             [&](const LowFunc &F, const LowBlock &B, unsigned Call) {
               const auto S = source(F, B, Operations(B.Ops).take_front(Call),
                                     Argument, IsRoot, Work, Fixed);
               if (!S || !S->Def)
                 return false;
               if (S->Def->Opcode == NdOp::COPY && S->Def->Inputs[0].isConst())
                 Inputs.insert(static_cast<uint32_t>(S->Def->Inputs[0].Offset));
               else if (auto Bits = bitPositions(F, *S, IsRoot, Work, Fixed)) {
                 for (auto M = *Bits; M; M &= M - 1)
                   Inputs.insert(llvm::countr_zero(M));
               } else
                 return false;
               return Inputs.size() <= limits::kMaxScalarBranchFiniteValues;
             },
             Fixed ? &Fixed->Table : nullptr) &&
         !Inputs.empty();
}

struct Equality {
  NdVar Argument;
  NdVar Mask;
  uint32_t Value;
  bool Taken;
};

// (argument - immediate) == mask, with the subtraction in the same W
// lane as CMP. Either polarity may implement an early exit.
std::optional<Equality> equality(const LowFunc &F, const LowBlock &B,
                                 RootQuery IsRoot, size_t &Work) {
  const Operations Ops(B.Ops);
  if (Ops.size() < 9 || Ops.back().Opcode != NdOp::COND_BR ||
      !Ops.back().Inputs[0].isConst() ||
      Ops.back().Inputs[0].Offset == B.EndAddr)
    return std::nullopt;
  const auto &Test = Ops[Ops.size() - 2];
  if ((Test.Opcode != NdOp::COPY && Test.Opcode != NdOp::BOOL_NOT) ||
      Test.Output != Ops.back().Inputs[1] || Test.Addr != Ops.back().Addr ||
      Test.Inputs[0] != NdVar::reg(a64reg::ZFLAG, 1))
    return std::nullopt;
  auto Cmp = comparison(Ops.drop_back(2));
  if (!Cmp || Cmp->Left.Size != 4 || !Cmp->Right.isReg() ||
      Cmp->Right.Size != 4)
    return std::nullopt;
  auto Prefix = Cmp->Prefix;
  const auto *Sub = lastDefinition(Prefix, Cmp->Left);
  if (!Sub || Sub->Opcode != NdOp::INT_SUB || Sub->Output != Cmp->Left ||
      !Sub->Inputs[1].isConst() || Sub->Inputs[0].Size != 4)
    return std::nullopt;
  const auto Input = source(F, B, Prefix, Sub->Inputs[0], IsRoot, Work);
  if (!Input || Input->Def)
    return std::nullopt;
  return Equality{Input->Lane, Cmp->Right,
                  static_cast<uint32_t>(Sub->Inputs[1].Offset),
                  Test.Opcode == NdOp::COPY};
}

// If reaching this comparison with a different difference would require
// passing an earlier equality exit, that value cannot reach the branch.
// Stop at the actual mask definition: a second execution of the SELECT
// is an independent choice even when it has the same static address.
bool excluded(const LowFunc &F, const LowBlock &Block, const Equality &Final,
              uint32_t Difference, RootQuery IsRoot, size_t &Work) {
  llvm::SmallVector<const LowBlock *, 8> Todo{&Block};
  llvm::SmallDenseSet<int, 8> Seen;
  while (!Todo.empty()) {
    const auto *B = Todo.pop_back_val();
    if (!Seen.insert(B->Id).second)
      continue;
    if (!spend(Work, 1 + B->Ops.size() + B->Preds.size()) || B->Preds.empty() ||
        !B->ExceptionalPreds.empty() || IsRoot(B->StartAddr))
      return false;
    for (const auto &Op : B->Ops)
      if (writes(Op, Final.Mask) || destroysInput(Op, Final.Mask))
        return false;
    for (int I : B->Preds) {
      const auto &P = F.Blocks[I];
      if (const auto Prior = equality(F, P, IsRoot, Work);
          Prior && Prior->Argument == Final.Argument &&
          Prior->Mask == Final.Mask && Prior->Value == Difference &&
          (Prior->Taken ? P.EndAddr : P.Ops.back().Inputs[0].Offset) ==
              B->StartAddr)
        continue;
      Todo.push_back(&P);
    }
  }
  return true;
}

} // namespace

std::optional<va_t> savedLinkReturn(const BinaryImage &Img, const LowFunc &F,
                                    CallerLift Lift,
                                    const ExecutableCodeOwnerIndex *Owners,
                                    RootQuery IsRoot, size_t &Work) {
  if (!Lift || F.Blocks.empty() || !F.JumpTables.empty())
    return std::nullopt;
  const auto &First = F.Blocks.front();
  const auto &Last = F.Blocks.back();
  if (First.StartAddr != F.Entry || !First.Preds.empty() || First.Ops.empty() ||
      Last.Ops.empty() || !Last.Succs.empty())
    return std::nullopt;
  const auto &Ret = Last.Ops.back();
  if (Ret.Opcode != NdOp::INDIR_BR || Ret.NumInputs != 1 ||
      Ret.Addr + 4 != Last.EndAddr)
    return std::nullopt;
  const NdVar Saved = Ret.Inputs[0];
  if (!Saved.isReg() || Saved.Size != 8 || Saved.Offset < a64reg::X19 ||
      Saved.Offset > a64reg::X28 || Saved.Offset % 8)
    return std::nullopt;
  const size_t Prefix = First.Ops.front().Opcode == NdOp::NOP;
  if (First.Ops.size() <= Prefix)
    return std::nullopt;
  const auto &Save = First.Ops[Prefix];
  if (Save.Addr != F.Entry + 4 * Prefix || Save.Opcode != NdOp::COPY ||
      Save.Output != Saved || Save.NumInputs != 1 ||
      Save.Inputs[0] != NdVar::reg(a64reg::X30, 8))
    return std::nullopt;
  if (!isRegisterReturn(Img, Ret.Addr, Saved.Offset))
    return std::nullopt;

  // Only the entry can reach the save. Require one contiguous, fully
  // decoded graph with no other independent entry and no patchable exit.
  // Do not infer register preservation from the callee's name or ABI.
  const auto &K = *Img.AArch64LinuxKernel;
  // In a single-entry projection, another kallsyms label need not have
  // been selected as a CFG root. It can veto this proof, not split the CFG.
  const auto Label = llvm::upper_bound(K.EmbeddedTextStarts, F.Entry);
  if (Label != K.EmbeddedTextStarts.end() && *Label < Last.EndAddr)
    return std::nullopt;
  GuardCallees Callees{Img, Lift, Owners, Saved, Work, F.Entry};
  llvm::SmallVector<va_t, 4> Calls;
  va_t Next = F.Entry;
  for (const auto &B : F.Blocks) {
    if (B.StartAddr != Next || B.EndAddr <= Next ||
        (&B != &First && B.Preds.empty()) || (&B != &Last && B.Succs.empty()) ||
        !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
        !spend(Work, B.Ops.size() + B.InstructionBoundaries.size() + 1))
      return std::nullopt;
    for (const auto &I : B.InstructionBoundaries) {
      if (I.Address != Next || I.Size != 4 ||
          (Next != F.Entry && IsRoot(Next)) ||
          hasLowInstructionControlFlag(
              I.ControlFlags, LowInstructionControlFlag::InstructionGuard))
        return std::nullopt;
      Next += 4;
    }
    if (Next != B.EndAddr)
      return std::nullopt;
    for (const auto &Op : B.Ops) {
      if (&Op == &Save || &Op == &Ret)
        continue;
      if (writes(Op, Saved) || Op.Opcode == NdOp::RETURN ||
          touchesStackPointer(Op) || !GuardCallees::explicitEffects(Op))
        return std::nullopt;
      if (Op.Opcode == NdOp::CALL) {
        if (Op.NumInputs != 1 || !Op.Inputs[0].isConst())
          return std::nullopt;
        Calls.push_back(Op.Inputs[0].Offset);
      }
    }
  }
  // A caller without an alternatives index needs one bounded physical
  // scan of its entire contiguous range, not one scan per basic block.
  const auto Jumps = aarch64LinuxJumpLabelsFrom(Img, F.Entry);
  if (Calls.empty() || (!Jumps.empty() && Jumps.front().Site < Next) ||
      !K.exceptionSitesIn(F.Entry, Next).empty() ||
      !spend(Work, 1 + 2 * Img.BytePatchRanges.size()) ||
      (K.AlternativeSites.empty() && !spend(Work, K.TableSize)) ||
      K.mayPatchInstructions(Img, F.Entry, Next) ||
      !llvm::all_of(Calls, [&](va_t C) { return Callees.preserves(C); }))
    return std::nullopt;
  return Ret.Addr;
}

std::optional<uint32_t> kernelTablePrefix(const BinaryImage &Img, va_t Entry,
                                          KernelTableUse Table, NdVar Argument,
                                          CallerLift Lift, RootQuery IsRoot,
                                          size_t &Work) {
  Values Inputs;
  KernelCallerInputs Fixed{Img, Table};
  if (!callInputs(Img, Entry, Argument, Lift, IsRoot, Work, Inputs, &Fixed) ||
      Inputs.size() < limits::kMinJumpTableEntries ||
      llvm::any_of(Inputs, [&](uint32_t V) { return V >= Inputs.size(); }) ||
      llvm::any_of(Fixed.Sites, IsRoot) || !Fixed.closed())
    return std::nullopt;
  return static_cast<uint32_t>(Inputs.size());
}

bool stableMaskedDispatch(
    const BinaryImage &Img, va_t Begin, va_t Load, va_t Branch, NdVar Initial,
    std::pair<va_t, va_t> Coverage,
    llvm::function_ref<Operations(va_t)> Previous,
    llvm::function_ref<llvm::ArrayRef<std::pair<va_t, va_t>>(va_t)> Incoming,
    size_t &Work) {
  const auto &K = *Img.AArch64LinuxKernel;
  if ((!K.TableSize && K.AlternativeSites.empty()) || !gprBit(Initial) ||
      (Initial.Size != kAddressMemoryNarrowIndexBytes &&
       Initial.Size != kAddressMemoryPointerBytes) ||
      Begin > Load || Load >= Branch || Branch > InvalidVA - 4)
    return true;
  const va_t End = Branch + 4;
  if (!spend(Work, 1 + 2 * Img.BytePatchRanges.size()))
    return false;
  if (!K.AlternativeSites.empty() &&
      !K.mayPatchInstructions(Img, Coverage.first, Coverage.second))
    return true;

  // A copied selector may be defined before an unconditional B. Check
  // both sides of each such edge, but not unrelated code in the gap.
  // This rejects unstable evidence only; it cannot establish a bound.
  GuardPatches Patches{Img, Work, Initial};
  GuardPatches::LiveGPRs LiveAfter;
  Initial.Size = kAddressMemoryNarrowIndexBytes;
  // nullopt = incomplete; false = no mask here (other guards are
  // unaffected); true = a mask reaches the dispatch on this path.
  auto Visit = [&](auto &&Self, va_t First, va_t Limit, NdVar Index,
                   uint32_t Live, unsigned Depth) -> std::optional<bool> {
    if (Depth >= limits::kMaxJumpTableGuardExpressionDepth ||
        !spend(Work, 2 + 4 * Img.BytePatchRanges.size()))
      return std::nullopt;
    const bool AtRisk =
        K.AlternativeSites.empty() || K.mayPatchInstructions(Img, First, Limit);
    bool Found = false;
    va_t PC = Limit;
    while (PC - First >= 4) {
      PC -= 4;
      Operations Ops = Previous(PC);
      if (Ops.empty() || !spend(Work, 2 + Ops.size() * 8))
        return std::nullopt;
      if (AtRisk)
        LiveAfter[PC] |= Live;
      uint32_t Reads = 0, Writes = 0;
      for (const auto &Op : Ops) {
        for (int I = 0; I < Op.NumInputs; ++I)
          Reads |= gprBit(Op.Inputs[I]) & ~Writes;
        Writes |= gprBit(Op.Output);
      }
      if (PC == Branch || (Writes & Live))
        Live = (Live & ~Writes) | Reads;
      if (!Depth && PC >= Load)
        continue;
      const LowOp *Def = lastDefinition(Ops, Index);
      if (!Def)
        continue;
      if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
          gprBit(Def->Inputs[0]) && Def->Output.Size == Def->Inputs[0].Size) {
        Index.Offset = Def->Inputs[0].Offset;
        continue;
      }
      if (Def->Opcode != NdOp::INT_AND || Def->NumInputs != 2 ||
          Def->Inputs[0].isConst() == Def->Inputs[1].isConst())
        return false;
      Found = true;
      break;
    }
    if (!Found) {
      auto Preds = Incoming(First);
      if (!Work)
        return std::nullopt;
      for (auto [A, B] : Preds) {
        auto From = Self(Self, A, B, Index, Live, Depth + 1);
        if (!From)
          return std::nullopt;
        Found |= *From;
      }
      if (!Found)
        return false;
    }
    if (!AtRisk || (PC != First && !K.AlternativeSites.empty() &&
                    !K.mayPatchInstructions(Img, PC, Limit)))
      return true;
    if (!spend(Work, 2 * Img.BytePatchRanges.size()) || !K.TableSize ||
        Img.hasBytePatchIn(K.TableStart, K.TableSize) ||
        Img.hasBytePatchIn(PC, Limit - PC))
      return std::nullopt;
    Patches.Ranges.emplace_back(PC, Limit);
    return true;
  };
  const auto Result = Visit(Visit, Begin, End, Initial, 0, 0);
  return Result.has_value() &&
         Patches.unchanged(GuardPatches::Scope::Guard, &LiveAfter);
}

std::optional<std::pair<va_t, va_t>>
provenKernelCallGuard(const BinaryImage &Img, const LowFunc &F, CallerLift Lift,
                      RootQuery IsRoot, size_t &Work) {
  if (F.Blocks.empty() || !Work)
    return std::nullopt;
  const auto &Entry = F.Blocks.front();
  if (Entry.StartAddr != F.Entry || !Entry.Preds.empty() ||
      !Entry.ExceptionalPreds.empty())
    return std::nullopt;
  Values Inputs;
  // Only a verified landing pad may precede the comparison. A scheduled
  // write or another no-op does not fit the protected entry extent.
  if (const auto G = upperGuard(Entry);
      G &&
      (G->Prefix.empty() ||
       (G->Prefix.size() == 1 && G->Prefix.front().Opcode == NdOp::NOP &&
        G->Prefix.front().Addr == F.Entry)) &&
      Entry.Ops.back().Addr - F.Entry == kernelGuardOffset(Img, F.Entry)) {
    if (callInputs(Img, F.Entry, G->Index, Lift, IsRoot, Work, Inputs) &&
        llvm::all_of(Inputs, [&](uint32_t V) { return V <= G->Maximum; }))
      return std::pair(Entry.Ops.back().Addr,
                       G->OnTakenEdge ? Entry.Ops.back().Inputs[0].Offset
                                      : Entry.EndAddr);
    return std::nullopt;
  }
  for (const auto &B : llvm::reverse(F.Blocks)) {
    const auto Test = equality(F, B, IsRoot, Work);
    if (!Test)
      continue;
    const auto Mask = source(F, B, B.Ops, Test->Mask, IsRoot, Work);
    if (!Mask || !Mask->Def || Mask->Def->Opcode != NdOp::SELECT ||
        Mask->Def->Output.Size != 4 || !Mask->Def->Inputs[1].isConst() ||
        !Mask->Def->Inputs[2].isConst())
      continue;
    if (!callInputs(Img, F.Entry, Test->Argument, Lift, IsRoot, Work, Inputs))
      return std::nullopt;
    for (uint32_t V : Inputs)
      for (const auto &Choice : {Mask->Def->Inputs[1], Mask->Def->Inputs[2]}) {
        const uint32_t Diff = V - static_cast<uint32_t>(Choice.Offset);
        if (Diff != Test->Value && !excluded(F, B, *Test, Diff, IsRoot, Work))
          return std::nullopt;
      }
    return std::pair(B.Ops.back().Addr,
                     Test->Taken ? B.Ops.back().Inputs[0].Offset : B.EndAddr);
  }
  return std::nullopt;
}

std::optional<va_t> provenGuardSuccessor(const BinaryImage &Img,
                                         const LowFunc &Func,
                                         const LowBlock &Block, CallerLift Lift,
                                         const ExecutableCodeOwnerIndex *Owners,
                                         RootQuery IsRoot, size_t &Work) {
  const auto Guard = upperGuard(Block);
  if (!Guard || (!boundedPaths(Img, Func, Block, *Guard, IsRoot, Work) &&
                 !countedLoop(Img, Func, Block, *Guard, IsRoot, Work) &&
                 !(Img.AArch64LinuxKernel &&
                   biasedWordGuard(Img, Func, Block, *Guard, Lift, Owners,
                                   IsRoot, Work))))
    return std::nullopt;
  return Guard->OnTakenEdge ? Block.Ops.back().Inputs[0].Offset : Block.EndAddr;
}

} // namespace neverd::aarch64
