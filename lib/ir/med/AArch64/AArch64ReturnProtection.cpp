//===- AArch64ReturnProtection.cpp - Source return protection -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/AArch64/AArch64ReturnProtection.h"

#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedNoReturn.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/lift/AArch64/AArch64Regs.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <map>
#include <tuple>
#include <vector>

namespace neverd {
namespace {
using Key = std::tuple<MedVar::VarKind, int, int>;
Key key(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer}; }
using Position = std::pair<int, size_t>;

Intrinsic intrinsic(const MedOp &Op) {
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs && Op.Inputs[0].isConst()
             ? static_cast<Intrinsic>(Op.Inputs[0].ConstVal)
             : Intrinsic::None;
}

bool linkCarrier(const MedVar &V) {
  // Other architectural registers can be implicit call/return operands even
  // when no MedOp reads them. In particular, do not absorb a COPY to X0.
  return V.Kind == MedVar::Temp ||
         (V.Kind == MedVar::Reg && V.RegOff == a64reg::X30);
}

bool transport(const MedVar &V) { return V.Size == 8 && linkCarrier(V); }

bool linkView(const MedOp &Op) {
  if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
    return Op.Output.Size == Op.Inputs[0].Size &&
           (Op.Output.Size == 4 || Op.Output.Size == 8);
  // SSA materializes W30 when a function uses the link register as scratch.
  // Its low view of a signed LR is private only if all its consumers are.
  return Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
         Op.Output.Kind == MedVar::Reg && Op.Output.Size == 4 &&
         Op.Inputs[0].Size == 8 && Op.Inputs[1].isConst() &&
         Op.Inputs[1].ConstVal == 0;
}

class ReturnProtectionProof {
  const MedFunc &Func;
  BinaryFormat Format;
  bool LinuxKernel;
  std::map<int, const MedBlock *> Blocks;
  std::map<Key, const MedOp *> Definitions;
  std::map<Key, std::pair<const PhiNode *, int>> Phis;
  llvm::DenseMap<const MedOp *, Position> Positions;
  mutable EntryStackOffsetProof StackOffsets;
  std::set<const MedOp *> Signs, Auths;
  std::map<int64_t, llvm::SmallVector<const MedOp *, 1>> Saves;
  AArch64ReturnProtectionProjection Result;

  std::optional<int64_t> offset(const MedVar &V) const {
    return V.isConst() ? std::nullopt : StackOffsets.offset(V);
  }

  std::vector<int> predecessors(const MedBlock &Block) const {
    auto Preds = Block.Preds;
    for (const auto &Edge : Block.ExceptionalPreds)
      Preds.push_back(Edge.BlockId);
    return Preds;
  }

  std::vector<int> successors(const MedBlock &Block) const {
    auto Succs = Block.Succs;
    for (const auto &Edge : Block.ExceptionalSuccs)
      Succs.push_back(Edge.BlockId);
    return Succs;
  }

  bool reaches(Position From, Position To) const {
    if (From.first == To.first && From.second < To.second)
      return true;
    std::vector<int> Pending = successors(*Blocks.at(From.first));
    std::set<int> Seen;
    while (!Pending.empty()) {
      const int Id = Pending.back();
      Pending.pop_back();
      if (Id == To.first)
        return true;
      if (!Seen.insert(Id).second || !Blocks.count(Id))
        continue;
      const auto Next = successors(*Blocks.at(Id));
      Pending.insert(Pending.end(), Next.begin(), Next.end());
    }
    return false;
  }

  bool signedBefore(Position At) const {
    return std::any_of(Signs.begin(), Signs.end(), [&](const MedOp *Sign) {
      return reaches(Positions.lookup(Sign), At);
    });
  }

  bool saveDominates(const MedOp &Save, const MedOp &Load) const {
    const auto S = Positions.lookup(&Save), L = Positions.lookup(&Load);
    if (S.first == L.first)
      return S.second < L.second;
    // The save precedes every transfer in its block, including any call that
    // could dispatch to a handler. Avoiding that block must make LOAD
    // unreachable from every independent entry.
    for (size_t I = 0; I < S.second; ++I) {
      const auto Op = Blocks.at(S.first)->Ops[I].Opcode;
      if (Op == NdOp::CALL || Op == NdOp::INDIR_CALL || Op == NdOp::COND_BR ||
          Op == NdOp::BRANCH || Op == NdOp::INDIR_BR || Op == NdOp::RETURN)
        return false;
    }
    // Address-taken labels and exception landing pads retain this invocation's
    // frame. The entry save runs before any call can enter a handler; those
    // analysis roots are not independent native calls that bypass its prologue.
    if (S.first == Func.Blocks.front().Id)
      return true;
    std::vector<int> Pending{Func.Blocks.front().Id};
    for (const auto &[Id, Block] : Blocks)
      if (Func.ModuleAnalysisRoots.count(Block->StartAddr))
        Pending.push_back(Id);
    std::set<int> Seen;
    while (!Pending.empty()) {
      const int Id = Pending.back();
      Pending.pop_back();
      if (Id == S.first || !Seen.insert(Id).second)
        continue;
      if (Id == L.first || !Blocks.count(Id))
        return false;
      const auto Next = successors(*Blocks.at(Id));
      Pending.insert(Pending.end(), Next.begin(), Next.end());
    }
    return true;
  }

  /// Forward the x18 depth along every edge of the proved C frame. The
  /// shadow intrinsics already authenticate the original indexed transfers.
  /// A mixed-depth join or a caller-visible cursor excludes the frame.
  bool provesShadowFrame(const std::set<Key> &SignedValues,
                         size_t ShadowTransfers) const {
    if ((!LinuxKernel && Format != BinaryFormat::ELF) ||
        llvm::any_of(Func.ModuleAnalysisRoots,
                     [&](va_t Root) { return Root != Func.Entry; }))
      return false;
    llvm::SmallVector<std::pair<int, bool>, 8> Pending{
        {Func.Blocks.front().Id, false}};
    llvm::SmallDenseMap<int, bool, 8> Incoming;
    size_t Transfers = 0;
    const auto IsCursor = [](const MedVar &V) {
      return V.Kind == MedVar::Reg && V.Size && V.RegOff - a64reg::X18 < 8;
    };
    for (const auto &Call : Func.CallInfos)
      if (std::any_of(Call.Args.begin(), Call.Args.end(), IsCursor))
        return false;
    while (!Pending.empty()) {
      auto [Id, Saved] = Pending.pop_back_val();
      auto [Seen, Inserted] = Incoming.try_emplace(Id, Saved);
      if (!Inserted) {
        if (Seen->second != Saved)
          return false;
        continue;
      }
      auto At = Blocks.find(Id);
      if (At == Blocks.end())
        return false;
      const auto &Block = *At->second;
      if (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())
        return false;
      for (const auto &Phi : Block.Phis)
        if (IsCursor(Phi.Output) ||
            (Phi.ExceptionalEntry && IsCursor(*Phi.ExceptionalEntry)) ||
            std::any_of(Phi.Args.begin(), Phi.Args.end(),
                        [&](const auto &Arg) { return IsCursor(Arg.second); }))
          return false;

      bool Terminal = false;
      for (const auto &Op : Block.Ops) {
        if (IsCursor(Op.Output) ||
            std::any_of(Op.Inputs.begin(), Op.Inputs.begin() + Op.NumInputs,
                        IsCursor) ||
            std::any_of(Op.IntrinsicOutputs.begin(), Op.IntrinsicOutputs.end(),
                        IsCursor))
          return false;
        if (intrinsic(Op) == Intrinsic::A64_ShadowCallStackPush) {
          if (Saved || Op.NumInputs != 2 || Op.Output.Size ||
              Op.Inputs[1].Size != 8 || !SignedValues.count(key(Op.Inputs[1])))
            return false;
          Saved = true;
          ++Transfers;
        } else if (intrinsic(Op) == Intrinsic::A64_ShadowCallStackPop) {
          if (!Saved || Op.NumInputs != 1 || !transport(Op.Output))
            return false;
          Saved = false;
          ++Transfers;
        } else if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
          if (Op.IsTailCall ? Saved && !Op.DoesNotReturn : !Saved)
            return false;
          Terminal = Op.IsTailCall || Op.DoesNotReturn;
        } else if (Op.Opcode == NdOp::RETURN ||
                   (Op.Opcode == NdOp::INDIR_BR && Block.Succs.empty())) {
          if (Saved)
            return false;
          Terminal = true;
        } else if (isArchitecturalNoReturn(Op)) {
          Terminal = true;
        }
        if (Terminal)
          break;
      }
      if (!Terminal)
        for (int Succ : Block.Succs)
          Pending.emplace_back(Succ, Saved);
    }
    return Transfers == ShadowTransfers;
  }

  bool returnedLink(const MedVar &Value, Position At) const {
    std::vector<std::pair<MedVar, Position>> Pending{{Value, At}};
    std::set<std::tuple<Key, Position>> Seen;
    bool Anchored = false;
    while (!Pending.empty()) {
      const auto [V, Use] = Pending.back();
      Pending.pop_back();
      if (!Seen.emplace(key(V), Use).second)
        continue;
      if (V.Size != 8 || V.isConst())
        return false;
      const auto Def = Definitions.find(key(V));
      if (Def != Definitions.end() && Auths.count(Def->second)) {
        Anchored = true;
        continue;
      }
      if (isEntryLiveInValue(Func, V, a64reg::X30)) {
        // An unsigned early return is legal only on the arm that never signed
        // LR. Do not bless a signed arm that bypasses authentication.
        if (signedBefore(Use))
          return false;
        Anchored = true;
        continue;
      }
      if (Def != Definitions.end() && Def->second->Opcode == NdOp::COPY &&
          Def->second->NumInputs == 1 && Def->second->Inputs[0] != V) {
        Pending.emplace_back(Def->second->Inputs[0], Use);
        continue;
      }
      const auto Phi = Phis.find(key(V));
      if (Phi == Phis.end() || Phi->second.first->Args.empty() ||
          Phi->second.first->ExceptionalEntry)
        return false;
      // A PHI selects along its incoming edges. A later signing operation
      // cannot be evaded by following an old unsigned input back past it.
      for (const MedOp *Sign : Signs)
        if (reaches({Phi->second.second, 0}, Positions.lookup(Sign)) &&
            reaches(Positions.lookup(Sign), Use))
          return false;
      for (const auto &[Pred, Arg] : Phi->second.first->Args) {
        if (!Blocks.count(Pred))
          return false;
        Pending.emplace_back(Arg, Position{Pred, Blocks.at(Pred)->Ops.size()});
      }
    }
    return Anchored;
  }

  template <typename Predicate>
  bool registerBefore(uint64_t Register, Position At, Predicate Accept) const {
    std::vector<Position> Pending{At};
    std::set<Position> Seen;
    bool Anchored = false;
    while (!Pending.empty()) {
      const auto Point = Pending.back();
      Pending.pop_back();
      if (!Seen.insert(Point).second)
        continue;
      const auto &Block = *Blocks.at(Point.first);
      const MedVar *Value = nullptr;
      for (size_t I = Point.second; I-- > 0;) {
        const auto &Op = Block.Ops[I];
        if (Register == a64reg::X30 &&
            (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL))
          return false;
        if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == Register &&
            Op.Output.Size == 8) {
          Value = &Op.Output;
          break;
        }
      }
      if (!Value)
        for (const auto &Phi : Block.Phis)
          if (Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == Register &&
              Phi.Output.Size == 8) {
            Value = &Phi.Output;
            break;
          }
      if (Value) {
        if (!Accept(*Value, Point))
          return false;
        Anchored = true;
        continue;
      }
      const auto Preds = predecessors(Block);
      if (Preds.empty())
        return false;
      for (int Pred : Preds) {
        if (!Blocks.count(Pred))
          return false;
        Pending.emplace_back(Pred, Blocks.at(Pred)->Ops.size());
      }
    }
    return Anchored;
  }

  bool stackRestored(Position At) const {
    return registerBefore(a64reg::SP, At, [&](const MedVar &V, Position) {
      return offset(V) == 0;
    });
  }

  bool restoredBefore(const MedOp &Op) const {
    const auto At = Positions.lookup(&Op);
    return stackRestored(At) &&
           registerBefore(a64reg::X30, At, [&](const MedVar &V, Position Use) {
             return returnedLink(V, Use);
           });
  }

  // AAPCS64 puts the caller's FP immediately before the signed LR. When the
  // function publishes the address of that record (e.g. for profiling), the
  // compiler's real frame owns both words. Keep FP-relative local accesses
  // on the lifted stack. Only the store of FP itself reads the frame address.
  void projectFrameRecord(llvm::ArrayRef<const MedOp *> Stores,
                          llvm::ArrayRef<Position> Exits) {
    if (Stores.size() < 2 || Saves.empty() || Exits.empty() ||
        Func.CC != CallingConv::ARM_AAPCS || Func.AnalystStackFrame ||
        llvm::any_of(Func.ModuleAnalysisRoots,
                     [&](va_t Root) { return Root != Func.Entry; }))
      return;
    const auto *Save = Stores.front();
    const auto Slot = offset(Save->Inputs[0]);
    if (!Slot || *Slot < -Func.FrameSize || *Slot > -16 ||
        !isEntryLiveInValue(Func, Save->Inputs[1], a64reg::X29))
      return;
    const auto Link = Saves.find(*Slot + 8);
    if (Link == Saves.end() || Link->second.size() != 1 ||
        Link->second.front()->Addr != Save->Addr)
      return;
    const auto &Frame = Stores[1]->Inputs[1];
    const auto Setup = Definitions.find(key(Frame));
    if (Setup == Definitions.end() || offset(Frame) != Slot ||
        Positions.lookup(Save).first != Func.Blocks.front().Id ||
        Positions.lookup(Setup->second).first != Func.Blocks.front().Id ||
        !saveDominates(*Save, *Setup->second))
      return;
    for (const auto *Store : Stores.drop_front())
      if (Store->Inputs[1] != Frame || offset(Store->Inputs[0]) ||
          !saveDominates(*Setup->second, *Store))
        return;

    llvm::SmallVector<const MedOp *, 4> Restores;
    const auto Restored = [&](const MedVar &Value, Position) {
      auto Def = Definitions.find(key(Value));
      if (Def != Definitions.end() && Def->second->Opcode == NdOp::COPY &&
          Def->second->NumInputs == 1 &&
          Def->second->Inputs[0].Kind == MedVar::Temp &&
          Def->second->Inputs[0].Size == 8) {
        Restores.push_back(Def->second);
        Def = Definitions.find(key(Def->second->Inputs[0]));
      }
      if (Def == Definitions.end())
        return false;
      const auto *Load = Def->second;
      if (Load->Opcode != NdOp::LOAD || Load->NumInputs != 1 ||
          Load->MemoryOrdering != NdMemoryOrdering::None ||
          Load->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          offset(Load->Inputs[0]) != Slot || !saveDominates(*Save, *Load))
        return false;
      Restores.push_back(Load);
      return true;
    };
    for (const auto Exit : Exits)
      if (!registerBefore(a64reg::X29, Exit, Restored))
        return;

    // Check observers, overlapping writes, and consumers of each reload by
    // the same rules as the adjacent saved LR below.
    Saves[*Slot].push_back(Save);
    Result.Operations.insert(Save);
    Result.Operations.insert(Restores.begin(), Restores.end());
    for (const auto *Store : Stores.drop_front())
      Result.AddressReads.emplace(Store, Frame);
  }

  bool validReturn(const MedOp &Op) const {
    const auto At = Positions.lookup(&Op);
    if (!Func.SourceTypeHint)
      return Op.NumInputs == 1 && returnedLink(Op.Inputs[0], At) &&
             stackRestored(At);
    // The source signature has replaced the RETURN operands with data.
    // A fused RETAA/RETAB still authenticates its target at this instruction.
    const auto &Ops = Blocks.at(At.first)->Ops;
    for (size_t I = At.second; I-- > 0 && Ops[I].Addr == Op.Addr;)
      if (intrinsic(Ops[I]) == Intrinsic::A64_AuthBranch)
        return Auths.count(&Ops[I]) && stackRestored(At);
    return restoredBefore(Op);
  }

public:
  ReturnProtectionProof(const MedFunc &F, BinaryFormat Fmt, bool LinuxKernel)
      : Func(F), Format(Fmt), LinuxKernel(LinuxKernel),
        StackOffsets(F, Arch::AArch64, Fmt) {}

  std::optional<AArch64ReturnProtectionProjection> run() {
    if (Func.Blocks.empty() || !Func.Blocks.front().Preds.empty() ||
        Func.SkippedSSA || Func.EntryKind != StackEntryKind::Call)
      return std::nullopt;
    if (std::none_of(Func.Blocks.begin(), Func.Blocks.end(), [](const auto &B) {
          return std::any_of(B.Ops.begin(), B.Ops.end(), [](const auto &Op) {
            return intrinsic(Op) == Intrinsic::Pacia ||
                   intrinsic(Op) == Intrinsic::Pacib;
          });
        }))
      return std::nullopt;
    llvm::SmallVector<const MedOp *, 4> ShadowTransfers;
    llvm::SmallVector<const MedOp *, 2> FrameStores;
    bool Calls = false;
    for (const auto &Block : Func.Blocks) {
      Blocks.emplace(Block.Id, &Block);
      for (const auto &Phi : Block.Phis)
        Phis.emplace(key(Phi.Output), std::make_pair(&Phi, Block.Id));
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const auto &Op = Block.Ops[I];
        Positions.try_emplace(&Op, Position{Block.Id, I});
        const auto Kind = intrinsic(Op);
        if (Kind == Intrinsic::A64_ShadowCallStackPush ||
            Kind == Intrinsic::A64_ShadowCallStackPop)
          ShadowTransfers.push_back(&Op);
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
            Op.Inputs[1].Kind == MedVar::Reg &&
            Op.Inputs[1].RegOff == a64reg::X29 && Op.Inputs[1].Size == 8 &&
            Op.MemoryOrdering == NdMemoryOrdering::None &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
          FrameStores.push_back(&Op);
        if (Op.Output.Size && !Op.Output.isConst())
          Definitions.emplace(key(Op.Output), &Op);
        Calls |= (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
                 !Op.IsTailCall;
      }
    }

    std::set<Key> SignedValues;
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops)
        if ((intrinsic(Op) == Intrinsic::Pacia ||
             intrinsic(Op) == Intrinsic::Pacib) &&
            aarch64PAuthMedShapeIsValid(Op) && transport(Op.Output) &&
            isEntryLiveInValue(Func, Op.Inputs[1], a64reg::X30) &&
            offset(Op.Inputs[2]) == 0) {
          const bool BKey = intrinsic(Op) == Intrinsic::Pacib;
          if (!Signs.empty() && Result.Protection.BKey != BKey)
            return std::nullopt;
          Result.Protection.BKey = BKey;
          Signs.insert(&Op);
          SignedValues.insert(key(Op.Output));
          Result.Operations.insert(&Op);
        }
    if (Signs.empty())
      return std::nullopt;
    const auto &EntryLink = (*Signs.begin())->Inputs[1];
    Result.Protection.Leaf = !Calls;
    // A pop supplies the shadow copy once its matching push is proved.
    std::set<Key> ShadowLinks;
    for (const auto *Op : ShadowTransfers)
      if (intrinsic(*Op) == Intrinsic::A64_ShadowCallStackPop) {
        ShadowLinks.insert(key(Op->Output));
        SignedValues.insert(key(Op->Output));
      }

    // Follow the saved word, rather than requiring the save in block zero.
    // Each reload must have a dominating private store, including through a
    // conditional prologue; a missing initialization arm cannot supply it.
    std::set<Key> RestoredValues;
    const auto SignKind =
        Result.Protection.BKey ? Intrinsic::Pacib : Intrinsic::Pacia;
    const auto AuthKind =
        Result.Protection.BKey ? Intrinsic::Autib : Intrinsic::Autia;
    bool Changed = true;
    while (Changed) {
      Changed = false;
      for (const auto &Block : Func.Blocks) {
        for (const auto &Phi : Block.Phis) {
          if (!transport(Phi.Output) || Phi.Args.empty() ||
              Phi.ExceptionalEntry)
            continue;
          const auto AllFrom = [&](const std::set<Key> &Links) {
            return std::all_of(
                Phi.Args.begin(), Phi.Args.end(),
                [&](const auto &Arg) { return Links.count(key(Arg.second)); });
          };
          if (AllFrom(SignedValues))
            Changed |= SignedValues.insert(key(Phi.Output)).second;
          if (!ShadowLinks.empty() && AllFrom(ShadowLinks))
            Changed |= ShadowLinks.insert(key(Phi.Output)).second;
        }
        for (const auto &Op : Block.Ops) {
          const auto Kind = intrinsic(Op);
          bool Signed = Kind == SignKind && aarch64PAuthMedShapeIsValid(Op) &&
                        transport(Op.Output) && offset(Op.Inputs[2]) == 0 &&
                        RestoredValues.count(key(Op.Inputs[1]));
          if (Signed)
            Signs.insert(&Op);
          if (Kind == AuthKind && aarch64PAuthMedShapeIsValid(Op) &&
              transport(Op.Output) && offset(Op.Inputs[2]) == 0 &&
              SignedValues.count(key(Op.Inputs[1]))) {
            Changed |= RestoredValues.insert(key(Op.Output)).second;
            Auths.insert(&Op);
            Result.Operations.insert(&Op);
          }
          if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
              Op.Inputs[0].Size == 8 && transport(Op.Output)) {
            const auto Input = key(Op.Inputs[0]);
            Signed = SignedValues.count(Input);
            if (!ShadowLinks.empty() && ShadowLinks.count(Input))
              Changed |= ShadowLinks.insert(key(Op.Output)).second;
          }
          if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
              Op.Inputs[1].Size == 8 && SignedValues.count(key(Op.Inputs[1])) &&
              Op.MemoryOrdering == NdMemoryOrdering::None &&
              Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
            const auto Slot = offset(Op.Inputs[0]);
            if (!Slot || *Slot < -Func.FrameSize || *Slot > -8)
              return std::nullopt;
            if (Result.Operations.insert(&Op).second) {
              Saves[*Slot].push_back(&Op);
              Changed = true;
            }
          }
          if (!Saves.empty() && Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 &&
              transport(Op.Output) &&
              Op.MemoryOrdering == NdMemoryOrdering::None &&
              Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
            const auto Slot = offset(Op.Inputs[0]);
            const auto Save = Slot ? Saves.find(*Slot) : Saves.end();
            Signed = Save != Saves.end() &&
                     std::any_of(Save->second.begin(), Save->second.end(),
                                 [&](const auto *Store) {
                                   return saveDominates(*Store, Op);
                                 });
          }
          if (Signed) {
            Changed |= SignedValues.insert(key(Op.Output)).second;
            Result.Operations.insert(&Op);
          }
        }
      }
    }
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops) {
        const auto Kind = intrinsic(Op);
        if (Kind == Intrinsic::Xpaci && transport(Op.Output) &&
            aarch64PAuthMedShapeIsValid(Op)) {
          const auto Input = key(Op.Inputs[1]);
          const auto Def = Definitions.find(Input);
          // The original signature can also reach XPACI through a proved
          // private frame spill. Shadow transfers use a separate memory ABI.
          if ((Def != Definitions.end() && Signs.count(Def->second)) ||
              (ShadowTransfers.empty() && SignedValues.count(Input)))
            Result.AddressReads.emplace(&Op, EntryLink);
          continue;
        }
        if (Kind != Intrinsic::A64_AuthBranch ||
            !aarch64PAuthMedShapeIsValid(Op) ||
            Op.Inputs[2].ConstVal != (Result.Protection.BKey
                                          ? kAArch64PAuthKeyIB
                                          : kAArch64PAuthKeyIA) ||
            offset(Op.Inputs[3]) != 0 ||
            !SignedValues.count(key(Op.Inputs[1])) || !transport(Op.Output))
          continue;
        Auths.insert(&Op);
        Result.Operations.insert(&Op);
      }
    if (!ShadowTransfers.empty()) {
      // A compiled SCS epilogue authenticates the shadow copy of LR.
      if (std::any_of(Auths.begin(), Auths.end(),
                      [&](const auto *Auth) {
                        return !ShadowLinks.count(key(Auth->Inputs[1]));
                      }) ||
          !provesShadowFrame(SignedValues, ShadowTransfers.size()))
        return std::nullopt;
      Result.Protection.ShadowCallStack = true;
      Result.Operations.insert(ShadowTransfers.begin(), ShadowTransfers.end());
    }

    bool Exit = false;
    llvm::SmallVector<Position, 4> NormalExits;
    for (const auto &Block : Func.Blocks) {
      bool Terminated = false;
      for (const auto &Op : Block.Ops) {
        if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
            Op.IsTailCall && !Op.DoesNotReturn) {
          if (!restoredBefore(Op))
            return std::nullopt;
          NormalExits.push_back(Positions.lookup(&Op));
          Exit = Terminated = true;
        } else if (Op.Opcode == NdOp::RETURN) {
          if (!Terminated && !validReturn(Op))
            return std::nullopt;
          if (!Terminated)
            NormalExits.push_back(Positions.lookup(&Op));
          Exit = Terminated = true;
        } else if (Op.Opcode == NdOp::INDIR_BR && Block.Succs.empty()) {
          // This proves only removal of the LR recipe. An unresolved branch
          // stays unresolved: source projection cannot classify a tail call.
          if (!restoredBefore(Op))
            return std::nullopt;
          NormalExits.push_back(Positions.lookup(&Op));
          Exit = Terminated = true;
        } else if (intrinsic(Op) == Intrinsic::Eret) {
          // Exception return restores a separate architectural context.
          return std::nullopt;
        } else if (((Op.Opcode == NdOp::CALL ||
                     Op.Opcode == NdOp::INDIR_CALL) &&
                    Op.DoesNotReturn) ||
                   isArchitecturalNoReturn(Op)) {
          Exit = Terminated = true;
        }
      }
      if (!Terminated && Block.Succs.empty())
        return std::nullopt;
    }
    if (!Exit && !hasProvenNoReturnExit(Func, Arch::AArch64))
      return std::nullopt;

    // LR PHIs and W30 views can outlive their last actual consumer.
    // Follow them to an observable use before deciding whether to project.
    llvm::SmallDenseSet<uint64_t, 16> SavedScratch;
    if (!Result.AddressReads.empty() && Func.CC == CallingConv::ARM_AAPCS &&
        llvm::none_of(Func.ModuleAnalysisRoots,
                      [&](va_t Root) { return Root != Func.Entry; }) &&
        llvm::none_of(Func.Blocks, [](const MedBlock &Block) {
          return !Block.ExceptionalPreds.empty() ||
                 !Block.ExceptionalSuccs.empty();
        }))
      for (const auto &Op : Func.Blocks.front().Ops)
        if (Op.Opcode == NdOp::STORE && Op.PrologueSave && Op.NumInputs == 2) {
          const auto &Saved = Op.Inputs[1];
          if (Saved.Kind == MedVar::Reg && Saved.Size == 8 &&
              Saved.RegOff >= a64reg::X19 && Saved.RegOff <= a64reg::X28 &&
              isEntryLiveInValue(Func, Saved, Saved.RegOff))
            SavedScratch.insert(Saved.RegOff);
        }
    const auto IsScratch = [&](const MedVar &V) {
      return V.Kind == MedVar::Reg && SavedScratch.contains(V.RegOff);
    };
    projectFrameRecord(FrameStores, NormalExits);
    std::set<Key> Removed;
    llvm::SmallDenseSet<uint64_t, 4> RemovedScratch;
    const auto RemoveValue = [&](const MedVar &V) {
      if (IsScratch(V))
        RemovedScratch.insert(V.RegOff);
      return Removed.insert(key(V)).second;
    };
    for (const auto *Op : Result.Operations)
      if (Op->Output.Size)
        Removed.insert(key(Op->Output));
    Changed = true;
    while (Changed) {
      Changed = false;
      for (const auto &Block : Func.Blocks) {
        for (const auto &Phi : Block.Phis)
          if ((linkCarrier(Phi.Output) || IsScratch(Phi.Output)) &&
              !Phi.ExceptionalEntry &&
              std::any_of(Phi.Args.begin(), Phi.Args.end(), [&](const auto &A) {
                return Removed.count(key(A.second));
              }))
            Changed |= RemoveValue(Phi.Output);
        for (const auto &Op : Block.Ops)
          if ((linkCarrier(Op.Output) || IsScratch(Op.Output)) &&
              linkView(Op) && Removed.count(key(Op.Inputs[0]))) {
            Changed |= RemoveValue(Op.Output);
            Result.Operations.insert(&Op);
          }
      }
    }
    const auto EscapesSlot = [&](const MedVar &V) {
      if (Saves.empty())
        return false;
      const auto At = offset(V);
      return At && std::any_of(Saves.begin(), Saves.end(), [&](const auto &S) {
               return *At >= S.first && *At < S.first + 8;
             });
    };
    std::set<Key> Observed;
    for (const auto &Block : Func.Blocks) {
      for (const auto &Phi : Block.Phis)
        if (!transport(Phi.Output))
          Observed.insert(key(Phi.Output));
      for (const auto &Op : Block.Ops)
        if (!Result.Operations.count(&Op) &&
            !(Op.Opcode == NdOp::COPY && transport(Op.Output)))
          for (unsigned I = 0; I < Op.NumInputs; ++I)
            Observed.insert(key(Op.Inputs[I]));
    }
    for (const auto &Call : Func.CallInfos)
      for (const auto &Arg : Call.Args)
        Observed.insert(key(Arg));
    Changed = true;
    while (Changed) {
      Changed = false;
      for (const auto &Block : Func.Blocks) {
        for (const auto &Phi : Block.Phis)
          if (Observed.count(key(Phi.Output)))
            for (const auto &[Pred, V] : Phi.Args)
              Changed |= Observed.insert(key(V)).second;
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
              Observed.count(key(Op.Output)))
            Changed |= Observed.insert(key(Op.Inputs[0])).second;
      }
    }
    for (const auto &Block : Func.Blocks) {
      for (const auto &Phi : Block.Phis)
        for (const auto &[Pred, V] : Phi.Args)
          if ((Removed.count(key(V)) && !Removed.count(key(Phi.Output))) ||
              (EscapesSlot(V) && Observed.count(key(Phi.Output))))
            return std::nullopt;
      for (const auto &Op : Block.Ops) {
        if (Result.Operations.count(&Op) ||
            (Op.Opcode == NdOp::INTRINSIC && Result.AddressReads.count(&Op)))
          continue;
        if (Op.Opcode != NdOp::RETURN || Func.SourceTypeHint)
          for (unsigned I = 0; I < Op.NumInputs; ++I)
            if (Removed.count(key(Op.Inputs[I])))
              return std::nullopt;
        if (!Saves.empty() &&
            (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
            Op.NumInputs) {
          const auto At = offset(Op.Inputs[0]);
          const unsigned Bytes =
              Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
          for (const auto &[Slot, Save] : Saves)
            if (At && *At < Slot + 8 &&
                *At > Slot - static_cast<int64_t>(Bytes))
              return std::nullopt;
        }
        if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
            !Result.AddressReads.count(&Op) && EscapesSlot(Op.Inputs[1]))
          return std::nullopt;
      }
    }
    for (const auto &Call : Func.CallInfos)
      for (const auto &Arg : Call.Args)
        if (Removed.count(key(Arg)) || EscapesSlot(Arg))
          return std::nullopt;
    // These scratch registers have an ordinary prologue save. A projected
    // copy must also be dead at the ABI boundary, including at tail calls.
    for (uint64_t Reg : RemovedScratch)
      for (const auto At : NormalExits)
        if (!registerBefore(Reg, At, [&](const MedVar &V, Position) {
              return !Removed.count(key(V));
            }))
          return std::nullopt;
    for (const auto &Block : Func.Blocks)
      for (const auto &Phi : Block.Phis)
        if (Removed.count(key(Phi.Output)))
          Result.Phis.insert(&Phi);
    return Result;
  }
};
} // namespace

std::optional<AArch64ReturnProtectionProjection>
findAArch64ReturnProtection(const MedFunc &Func, BinaryFormat Format,
                            bool LinuxKernel) {
  // A proved physical body owns its exact instructions, including any
  // signing and shadow-stack accesses. Projecting a second C frame from
  // the scalar CFG can even import protection from an external tail path.
  if (Func.AArch64SVEContextRestore)
    return std::nullopt;
  return ReturnProtectionProof(Func, Format, LinuxKernel).run();
}
} // namespace neverd
