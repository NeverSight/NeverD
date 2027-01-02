//===- HighDemandedBytes.cpp - Demanded integer bits ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A value assembled from known bytes and the bytes of a register the function
// never set, such as a lane written into an undefined NEON register or the
// upper half an SSE conversion keeps, prints its unknown bytes as a trap even
// where no store, call, return, branch or trap ever depends on them.
//
// This pass finds which bits of each value an observable use depends on,
// walking back from those uses through truncations, extensions, byte merges,
// constant masks, constant shifts and carries, and through each variable to
// its definitions. An unknown leaf with no observed bit becomes zero; other
// pure definitions reuse integer bit projection. Observed unknown bits, calls,
// loads and possible traps retain their evaluation.
//
// A compare REP (CMPS, SCAS) takes the arithmetic flags only to return them
// unchanged when it runs no element: its flags result alone shows them, so
// they are demanded as that result is.
//
//===----------------------------------------------------------------------===//

#include "HighDCEDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/high/HighExprVisits.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighIntegerProjection.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"
#include "neverd/ir/intrinsics/X86/X86VectorLaneReads.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/bit.h"

#include <algorithm>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
namespace {

/// Keep the previous 64-byte extent, but retain each bit within that extent.
/// Coalescing a flag read to a byte would keep PF/AF/SF alive with CF and ZF.
using BitMask = llvm::APInt;
constexpr unsigned kDemandBits = 64 * 8;

BitMask allBytes(uint16_t Bytes, unsigned Width) {
  return BitMask::getLowBitsSet(
      Width, !Bytes ? Width : std::min<unsigned>(Width, Bytes * 8));
}

uint16_t exprBytes(const HighExpr &E) {
  if (E.Type && E.Type->Size)
    return E.Type->Size;
  return E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi ? E.Var.Size : 0;
}

/// The bits at or below the highest demanded one: a sum, difference,
/// product or negation carries only upward.
BitMask carryFill(const BitMask &Demand) {
  return BitMask::getLowBitsSet(Demand.getBitWidth(), Demand.getActiveBits());
}

/// The nonzero bits of \p Value, in a \p Bytes wide operand.
BitMask nonzeroBytes(uint64_t Value, uint16_t Bytes, unsigned Width) {
  return BitMask(Width, Value) & allBytes(Bytes, Width);
}

/// The operand bits a left shift by \p Bits reads for the result bits in
/// \p Demand: result bit b is operand bit b - Bits.
BitMask leftShiftSource(const BitMask &Demand, uint64_t Bits, uint16_t Bytes) {
  const unsigned Width = Demand.getBitWidth();
  return Bits >= Width ? BitMask(Width, 0)
                       : Demand.lshr(Bits) & allBytes(Bytes, Width);
}

/// The operand bits a right shift by \p Bits reads for the result bits in
/// \p Demand: result bit b is operand bit b + Bits, or the sign for an
/// arithmetic shift past the top.
BitMask rightShiftSource(const BitMask &Demand, uint64_t Bits, uint16_t Bytes,
                         bool Arithmetic) {
  const unsigned Width = Demand.getBitWidth();
  BitMask Source(Width, 0);
  const uint64_t Top = uint64_t(Bytes) * 8;
  if (Bits < Width)
    Source = Demand.shl(Bits) & allBytes(Bytes, Width);
  if (Arithmetic && Top && Top <= Width &&
      (Bits >= Top ? !Demand.isZero() : Demand.getActiveBits() > Top - Bits))
    Source.setBit(Top - 1);
  return Source & allBytes(Bytes, Width);
}

class DemandedBits {
public:
  DemandedBits(HighFunc &Func, Arch Architecture)
      : Func(Func), Architecture(Architecture) {}

  void run() {
    collectDefinitions();
    if (!MayHaveUnknown && Definitions.empty())
      return;
    seed();
    while (!Pending.empty() && Budget) {
      const HighExpr *E = Pending.back();
      Pending.pop_back();
      propagate(*E);
    }
    if (!Budget)
      return;
    if (MayHaveUnknown)
      replaceUndemandedLeaves();
    if (!Definitions.empty())
      projectDefinitions();
  }

private:
  HighFunc &Func;
  Arch Architecture;
  // LLVM APInt stores a 64-bit mask inline. Keep the full vector domain when
  // any expression has a wide or unknown extent; otherwise scalar masks need
  // no heap allocation. Selection finishes before the first demand is seeded.
  unsigned MaskWidth = 64;
  bool MayHaveUnknown = false;
  BitMask allBytes(uint16_t Bytes) const {
    return ::neverd::allBytes(Bytes, MaskWidth);
  }
  size_t Budget = ::neverd::limits::ir::kHighDemandedBytesVisitBudget;
  llvm::SmallDenseMap<const HighExpr *, BitMask, 16> NodeDemand;
  llvm::SmallDenseMap<HighSourceLocalIdentity, BitMask, 4> VarDemand;
  // An entry records an assignment even when its value cannot be followed,
  // as for an intrinsic output. A join copy need not cover every path.
  struct LocalDefinitions {
    llvm::SmallVector<const HighExpr *, 1> Values;
    bool JoinCopied = false;
  };
  llvm::SmallDenseMap<HighSourceLocalIdentity, LocalDefinitions, 4> Definitions;
  /// Which bits of each AND operand looked at may be nonzero.
  llvm::SmallDenseMap<const HighExpr *, BitMask, 8> MaybeNonzero;
  /// The status operands of the compare REPs met so far, by the variable
  /// each returns its flags in.
  std::map<HighSourceLocalIdentity, std::vector<const HighExpr *>>
      RepStatusByFlags;
  llvm::SmallVector<const HighExpr *, 16> Pending;

  /// A register, flag or temporary, which only its uses read.  A stack slot
  /// or parameter may also be read through memory, which no Var names.
  static bool readOnlyByUses(const MedVar &V) {
    return V.Kind == MedVar::Reg || V.Kind == MedVar::Flag ||
           V.Kind == MedVar::Temp;
  }

  /// Each variable's assigned values, which its uses' demand reaches.
  void collectDefinitions() {
    HighExprSet Seen;
    walkStmts(Func.Body, [&](HighStmt &S) {
      if (MaskWidth == 64)
        forEachExpr(S, [&](const ExprPtr &Root) {
          llvm::SmallVector<const HighExpr *, 16> Work;
          if (Root)
            Work.push_back(Root.get());
          while (!Work.empty() && MaskWidth == 64) {
            const auto *E = Work.pop_back_val();
            if (!Seen.insert(E).second)
              continue;
            const bool VoidEffect = E->Type &&
                                    E->Type->Kind == NdTypeKind::Void &&
                                    observableEvaluation(*E);
            if (exprBytes(*E) > 8 || (!exprBytes(*E) && !VoidEffect)) {
              MaskWidth = kDemandBits;
              // The width walk stops here, so unseen leaves remain possible.
              MayHaveUnknown = true;
              break;
            }
            // Definitions only grows. A known entry leaf stays known.
            // A later definition can only leave us doing extra work.
            if (!MayHaveUnknown && unknownLeaf(*E))
              MayHaveUnknown = true;
            E->forEachChildExpr([&](const ExprPtr &Child) {
              if (Child)
                Work.push_back(Child.get());
            });
          }
        });
      // A call assigns its intrinsic's further outputs as well.
      const HighExpr *Call =
          S.Kind == StmtKind::Call ? S.CallExpr.get() : S.Val.get();
      if (Call && Call->Kind == ExprKind::Call)
        for (const MedVar &Output : Call->IntrinsicOutputs)
          Definitions.try_emplace(highSourceLocalIdentity(Output));
      if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Phi)
        Definitions.try_emplace(highSourceLocalIdentity(S.Dst->Var));
      if (S.Kind != StmtKind::Assign || !S.Dst || S.Dst->Kind != ExprKind::Var)
        return;
      auto &Def = Definitions[highSourceLocalIdentity(S.Dst->Var)];
      Def.JoinCopied |= S.IsPhiCopy;
      if (S.Val && readOnlyByUses(S.Dst->Var))
        Def.Values.push_back(S.Val.get());
    });
  }

  /// The bits of \p E that may be nonzero: a constant's own; those a zero
  /// extension, a concatenation or a constant byte slice keeps of its
  /// operands'; and those of the one assignment of a variable assigned once.
  /// Every bit of its width otherwise, and once \p Work runs out.
  BitMask maybeNonzeroBits(const HighExpr &E, unsigned Depth,
                           unsigned &Work) const {
    const BitMask All = allBytes(exprBytes(E));
    if (!Work ||
        Depth > ::neverd::limits::ir::kHighDemandedBytesMaxConstantMaskDepth ||
        !E.Type || E.Type->Kind != NdTypeKind::Int)
      return All;
    --Work;
    const auto Operand = [&](size_t I) -> const HighExpr * {
      return I < E.Operands.size() ? E.Operands[I].get() : nullptr;
    };
    const auto Bits = [&](size_t I) {
      return maybeNonzeroBits(*Operand(I), Depth + 1, Work);
    };
    switch (E.Kind) {
    case ExprKind::Const:
      return nonzeroBytes(E.ConstVal, exprBytes(E), MaskWidth);
    case ExprKind::Var:
    case ExprKind::Phi:
      if (const auto It = Definitions.find(highSourceLocalIdentity(E.Var));
          It != Definitions.end() && !It->second.JoinCopied &&
          It->second.Values.size() == 1)
        return maybeNonzeroBits(*It->second.Values.front(), Depth + 1, Work) &
               All;
      return All;
    case ExprKind::UnaryOp:
      if (E.Op == NdOp::INT_ZEXT && E.Operands.size() == 1 && Operand(0))
        return Bits(0) & allBytes(exprBytes(*Operand(0))) & All;
      return All;
    case ExprKind::BinOp:
      if (E.Operands.size() != 2 || !Operand(0) || !Operand(1))
        return All;
      if (E.Op == NdOp::CONCAT) {
        const uint16_t Low = exprBytes(*Operand(1));
        if (!Low || Low >= 64)
          return All;
        return ((Bits(1) & allBytes(Low)) | Bits(0).shl(Low * 8)) & All;
      }
      if (E.Op == NdOp::SUBBYTES && Operand(1)->Kind == ExprKind::Const &&
          Operand(1)->ConstVal < 64)
        return Bits(0).lshr(static_cast<unsigned>(Operand(1)->ConstVal) * 8) &
               All;
      return All;
    default:
      return All;
    }
  }

  /// maybeNonzeroBits of \p E, once per node.
  const BitMask &maybeNonzero(const HighExpr &E) {
    auto [It, Inserted] = MaybeNonzero.try_emplace(&E, MaskWidth, 0);
    if (Inserted) {
      unsigned Work = ::neverd::limits::ir::kHighDemandedBytesMaybeNonzeroWork;
      It->second = maybeNonzeroBits(E, 0, Work);
    }
    return It->second;
  }

  void demand(const HighExpr *E, BitMask Mask) {
    if (!E || Mask.isZero() || !Budget)
      return;
    --Budget;
    // A literal or a bound input has neither a definition to follow nor
    // an unknown value to replace. Still charge the edge to the budget.
    if ((E->Kind == ExprKind::Const || E->Kind == ExprKind::IncomingStack ||
         E->Kind == ExprKind::EntryRegister) &&
        E->Operands.empty() && !E->IndirectTarget)
      return;
    if (auto [It, Inserted] = NodeDemand.try_emplace(E, std::move(Mask));
        !Inserted) {
      if (Mask.isSubsetOf(It->second))
        return;
      It->second |= Mask;
    }
    Pending.push_back(E);
  }

  void demandAll(const ExprPtr &E) {
    if (E)
      demand(E.get(), allBytes(exprBytes(*E)));
  }

  /// A node whose evaluation is observable whether or not its value is: a
  /// call, a memory access, an intrinsic, or an operation that can trap.
  static bool isPureUnpcklps(const HighExpr &E) {
    return E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::Unpcklps &&
           E.Operands.size() == 2 && E.Operands[0] && E.Operands[1] &&
           E.IntrinsicOutputs.empty() && !E.IndirectTarget &&
           E.MemoryOrdering == NdMemoryOrdering::None &&
           E.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           exprBytes(E) == 16 && exprBytes(*E.Operands[0]) == 16 &&
           exprBytes(*E.Operands[1]) == 16;
  }

  static bool observableEvaluation(const HighExpr &E) {
    if (isPureUnpcklps(E))
      return false;
    if (E.MemoryOrdering != NdMemoryOrdering::None ||
        E.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        E.IntrinsicId != Intrinsic::None || !E.IntrinsicOutputs.empty() ||
        E.IndirectTarget)
      return true;
    switch (E.Kind) {
    case ExprKind::Call:
    case ExprKind::Load:
    case ExprKind::Store:
      return true;
    case ExprKind::BinOp:
      return E.Op == NdOp::INT_DIV || E.Op == NdOp::INT_SDIV ||
             E.Op == NdOp::INT_REM || E.Op == NdOp::INT_SREM;
    default:
      return false;
    }
  }

  /// The bytes of a returned value C returns: the integer return type's, as
  /// a bound source declaration gives it or the lift inferred it. Zero for
  /// a void contract. None where a debug declaration, which only C's
  /// writer looks up, may replace it.
  std::optional<uint16_t> returnedBytes() const {
    TypeRef Type = Func.ReturnType;
    if (Func.SourceTypeHint && Func.SourceTypeHint->ReturnType)
      Type = Func.SourceTypeHint->ReturnType;
    else if (!Func.DebugName.empty())
      return std::nullopt;
    else if (Func.ReturnsNoValue)
      return 0;
    if (Type && Type->Kind == NdTypeKind::Void)
      return 0;
    if (!Type || Type->Kind != NdTypeKind::Int || !Type->Size)
      return std::nullopt;
    return Type->Size;
  }

  /// Every operand of every observable evaluation, and every root a
  /// statement reads for anything but a variable's value, is demanded whole.
  void seed() {
    // Observable operand demand depends only on the node, not on the root
    // that reaches it. The graph is unchanged throughout this seed phase.
    HighExprSet Seen;
    walkStmts(Func.Body, [&](HighStmt &S) {
      const bool DefinesVar =
          S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var;
      forEachExpr(S, [&](const ExprPtr &Root) {
        seedObservableEvaluations(Root, Seen);
        if (DefinesVar && &Root == &S.Dst)
          return;
        // Assignment can itself extend or truncate a value. Keep that whole
        // value unless its bit positions match the destination's exactly.
        if (DefinesVar && &Root == &S.Val && readOnlyByUses(S.Dst->Var) &&
            Root && exprBytes(*S.Dst) == exprBytes(*Root))
          return;
        // A function returns its value as its return type: `return v;` of
        // an int32_t v in an int8_t function reads v's low byte.
        if (S.Kind == StmtKind::Return && &Root == &S.RetVal && Root)
          if (const std::optional<uint16_t> Bytes = returnedBytes();
              Bytes && *Bytes < exprBytes(*Root)) {
            // A void contract observes no result bits. The observable
            // evaluations of the return expression were seeded above.
            if (*Bytes)
              demand(Root.get(), allBytes(*Bytes));
            return;
          }
        if (S.Kind == StmtKind::Assign && &Root == &S.Dst) {
          // An assignment through memory reads its address.
          Root->forEachChildExpr([&](const ExprPtr &C) { demandAll(C); });
          return;
        }
        demandAll(Root);
      });
    });
  }

  /// The status bits a compare REP reads for the bits read of its flags
  /// result \p Flags: the direction, and each flag it may return unchanged.
  BitMask repStatusDemand(const HighSourceLocalIdentity &Flags) const {
    BitMask Bits = BitMask::getOneBitSet(MaskWidth, X86RepDirectionShift);
    if (const auto Read = VarDemand.find(Flags); Read != VarDemand.end())
      Bits |= Read->second & BitMask(MaskWidth, X86RepFlagsMask);
    return Bits;
  }

  /// The status operand of \p E, a compare REP, which then joins those a
  /// later read of its flags result reaches.
  const HighExpr *repStatusOf(const HighExpr &E) {
    const auto Rep = x86RepContract(E.IntrinsicId);
    if (E.Kind != ExprKind::Call || !Rep || !Rep->Compare ||
        E.Operands.size() != 5 ||
        E.IntrinsicOutputs.size() != Rep->auxiliaryOutputs() ||
        !E.Operands[3] || exprBytes(*E.Operands[3]) != X86RepStatusBytes)
      return nullptr;
    const HighExpr *Status = E.Operands[3].get();
    auto &Known =
        RepStatusByFlags[highSourceLocalIdentity(E.IntrinsicOutputs.back())];
    if (std::find(Known.begin(), Known.end(), Status) == Known.end())
      Known.push_back(Status);
    return Status;
  }

  /// Demand what observable \p E reads of each operand: every byte, except
  /// where an intrinsic reads only some bytes of its vector operands or a
  /// compare REP only some bits of its status.
  void demandOperandsOf(const HighExpr &E) {
    const HighExpr *RepStatus = repStatusOf(E);
    E.forEachChildExpr([&](const ExprPtr &C) {
      if (C && C.get() == RepStatus) {
        demand(C.get(), repStatusDemand(highSourceLocalIdentity(
                            E.IntrinsicOutputs.back())));
        return;
      }
      if (C && E.Kind == ExprKind::Call && E.IntrinsicId != Intrinsic::None)
        if (const auto Read =
                x86VectorOperandReadBytes(E.IntrinsicId, exprBytes(*C))) {
          BitMask Bits(MaskWidth, 0);
          for (unsigned I = 0; I != MaskWidth / 8; ++I)
            if ((*Read >> I) & 1)
              Bits.setBits(I * 8, (I + 1) * 8);
          demand(C.get(), std::move(Bits));
          return;
        }
      demandAll(C);
    });
  }

  void seedObservableEvaluations(const ExprPtr &Root, HighExprSet &Seen) {
    llvm::SmallVector<const HighExpr *, 16> Stack;
    const auto Enqueue = [&](const ExprPtr &E) {
      if (!E || (E->Operands.empty() && !E->IndirectTarget))
        return; // No operand demand to seed, even for an observable leaf.
      if (firstVisitThroughOwner(E, Seen))
        Stack.push_back(E.get());
    };
    Enqueue(Root);
    while (!Stack.empty() && Budget) {
      const HighExpr *E = Stack.back();
      Stack.pop_back();
      --Budget;
      if (observableEvaluation(*E))
        demandOperandsOf(*E);
      E->forEachChildExpr(Enqueue);
    }
  }

  void propagate(const HighExpr &E) {
    if (observableEvaluation(E)) {
      demandOperandsOf(E);
      return;
    }
    if (E.Kind != ExprKind::Var && E.Kind != ExprKind::Phi &&
        (exprBytes(E) > 64 || std::any_of(E.Operands.begin(), E.Operands.end(),
                                          [](const ExprPtr &P) {
                                            return P && exprBytes(*P) > 64;
                                          }))) {
      E.forEachChildExpr([&](const ExprPtr &C) { demandAll(C); });
      return;
    }
    // Demanding a child can grow NodeDemand. Keep a value across those
    // insertions and process any new bits on the next visit.
    const BitMask D = NodeDemand.find(&E)->second;
    switch (E.Kind) {
    case ExprKind::Phi:
      // A join of incoming values, read as its variable too.
      E.forEachChildExpr([&](const ExprPtr &C) { demand(C.get(), D); });
      [[fallthrough]];
    case ExprKind::Var: {
      const auto Key = highSourceLocalIdentity(E.Var);
      auto [Demand, Inserted] = VarDemand.try_emplace(Key, D);
      if (!Inserted) {
        if (D.isSubsetOf(Demand->second))
          return;
        Demand->second |= D;
      }
      const auto It = Definitions.find(Key);
      if (It != Definitions.end())
        for (const HighExpr *Value : It->second.Values)
          demand(Value, Demand->second);
      // A compare REP that returns its flags here reads them in its status.
      if (const auto Rep = RepStatusByFlags.find(Key);
          Rep != RepStatusByFlags.end())
        for (const HighExpr *Status : Rep->second)
          demand(Status, repStatusDemand(Rep->first));
      return;
    }
    case ExprKind::Const:
    case ExprKind::Undef:
    case ExprKind::IncomingStack:
    case ExprKind::EntryRegister:
      return;
    case ExprKind::UnaryOp:
      propagateUnary(E, D);
      return;
    case ExprKind::BinOp:
      propagateBinary(E, D);
      return;
    case ExprKind::Cast:
    case ExprKind::BitCast:
      propagateCast(E, D);
      return;
    case ExprKind::Call:
      if (isPureUnpcklps(E)) {
        auto OnlyUnknown = [&](auto &&Self, const HighExpr &X, unsigned Depth) -> bool {
          if (Depth > 12)
            return false;
          if (unknownLeaf(X))
            return true;
          if ((X.Kind == ExprKind::Cast || X.Kind == ExprKind::BitCast ||
               (X.Kind == ExprKind::UnaryOp && X.Op == NdOp::INT_ZEXT)) &&
              X.Operands.size() == 1 && X.Operands[0])
            return Self(Self, *X.Operands[0], Depth + 1);
          if (X.Kind == ExprKind::BinOp &&
              (X.Op == NdOp::SUBBYTES || X.Op == NdOp::INT_RIGHT) &&
              X.Operands.size() == 2 && X.Operands[0] && X.Operands[1] &&
              X.Operands[1]->Kind == ExprKind::Const)
            return Self(Self, *X.Operands[0], Depth + 1);
          return false;
        };
        auto Upper4Unknown = [&](const HighExpr &Op) -> bool {
          const HighExpr *Cur = &Op;
          for (unsigned D = 0; D < 6; ++D) {
            if ((Cur->Kind == ExprKind::Cast || Cur->Kind == ExprKind::BitCast) &&
                Cur->Operands.size() == 1 && Cur->Operands[0]) {
              Cur = Cur->Operands[0].get();
              continue;
            }
            break;
          }
          if (Cur->Kind == ExprKind::BinOp && Cur->Op == NdOp::CONCAT &&
              Cur->Operands.size() == 2 && Cur->Operands[0] && Cur->Operands[1] &&
              exprBytes(*Cur->Operands[1]) == 4)
            return OnlyUnknown(OnlyUnknown, *Cur->Operands[0], 0);
          if (Cur->Kind == ExprKind::BinOp && Cur->Op == NdOp::INT_OR &&
              Cur->Operands.size() == 2 && Cur->Operands[0] && Cur->Operands[1]) {
            for (unsigned Side = 0; Side < 2; ++Side) {
              const HighExpr *Hi = Cur->Operands[Side].get();
              if (Hi->Kind == ExprKind::BinOp && Hi->Op == NdOp::INT_LEFT &&
                  Hi->Operands.size() == 2 && Hi->Operands[0] && Hi->Operands[1] &&
                  Hi->Operands[1]->Kind == ExprKind::Const &&
                  Hi->Operands[1]->ConstVal == 32 &&
                  OnlyUnknown(OnlyUnknown, *Hi->Operands[0], 0))
                return true;
            }
          }
          return false;
        };
        BitMask DstMask(MaskWidth, 0), SrcMask(MaskWidth, 0);
        DstMask |= D.extractBits(32, 0).zext(MaskWidth);
        if (!Upper4Unknown(*E.Operands[0]))
          DstMask |= D.extractBits(32, 64).zext(MaskWidth).shl(32);
        SrcMask |= D.extractBits(32, 32).zext(MaskWidth);
        if (!Upper4Unknown(*E.Operands[1]))
          SrcMask |= D.extractBits(32, 96).zext(MaskWidth).shl(32);
        demand(E.Operands[0].get(), std::move(DstMask));
        demand(E.Operands[1].get(), std::move(SrcMask));
        return;
      }
      E.forEachChildExpr([&](const ExprPtr &C) { demandAll(C); });
      return;
    default:
      E.forEachChildExpr([&](const ExprPtr &C) { demandAll(C); });
      return;
    }
  }

  static bool integer(const ExprPtr &E) {
    return E && E->Type && E->Type->Kind == NdTypeKind::Int;
  }

  void propagateUnary(const HighExpr &E, BitMask D) {
    const ExprPtr Only = E.Operands.size() == 1 ? E.Operands[0] : nullptr;
    if (!integer(Only) || !E.Type || E.Type->Kind != NdTypeKind::Int) {
      E.forEachChildExpr([&](const ExprPtr &C) { demandAll(C); });
      return;
    }
    const uint16_t Bytes = exprBytes(*Only);
    switch (E.Op) {
    case NdOp::INT_ZEXT:
      demand(Only.get(), D & allBytes(Bytes));
      return;
    case NdOp::INT_SEXT: {
      auto Source = D & allBytes(Bytes);
      if (Bytes && Bytes <= 64 && !(D & ~allBytes(Bytes)).isZero())
        Source.setBit(Bytes * 8 - 1);
      demand(Only.get(), std::move(Source));
    }
      return;
    case NdOp::INT_NOT:
      demand(Only.get(), D & allBytes(Bytes));
      return;
    case NdOp::INT_NEGATE:
      demand(Only.get(), carryFill(D) & allBytes(Bytes));
      return;
    default:
      demandAll(Only);
      return;
    }
  }

  void propagateCast(const HighExpr &E, BitMask D) {
    const ExprPtr Only = E.Operands.size() == 1 ? E.Operands[0] : nullptr;
    if (!integer(Only) || !E.Type || E.Type->Kind != NdTypeKind::Int) {
      E.forEachChildExpr([&](const ExprPtr &C) { demandAll(C); });
      return;
    }
    const uint16_t From = exprBytes(*Only);
    const uint16_t To = exprBytes(E);
    if (!From || !To) {
      demandAll(Only);
      return;
    }
    // A truncation keeps the low bytes; an extension adds bytes made of the
    // operand's sign (or of zero), which its top byte decides.
    BitMask Source = D & allBytes(std::min(From, To));
    if (To > From && From <= 64 && !(D & ~allBytes(From)).isZero())
      Source.setBit(From * 8 - 1);
    demand(Only.get(), Source);
  }

  void propagateBinary(const HighExpr &E, BitMask D) {
    if (E.Op == NdOp::SELECT && E.Operands.size() == 3 &&
        integer(E.Operands[1]) && integer(E.Operands[2]) && E.Type &&
        E.Type->Kind == NdTypeKind::Int &&
        exprBytes(*E.Operands[1]) == exprBytes(E) &&
        exprBytes(*E.Operands[2]) == exprBytes(E)) {
      demandAll(E.Operands[0]);
      demand(E.Operands[1].get(), D);
      demand(E.Operands[2].get(), D);
      return;
    }
    if (E.Operands.size() != 2 || !integer(E.Operands[0]) || !E.Operands[1] ||
        !E.Type || E.Type->Kind != NdTypeKind::Int) {
      E.forEachChildExpr([&](const ExprPtr &C) { demandAll(C); });
      return;
    }
    const ExprPtr &L = E.Operands[0];
    const ExprPtr &R = E.Operands[1];
    const uint16_t Bytes = exprBytes(*L);
    const auto Constant = [](const ExprPtr &X) {
      return X && X->Kind == ExprKind::Const;
    };
    switch (E.Op) {
    case NdOp::SUBBYTES:
      if (Constant(R) && R->ConstVal < 64) {
        demand(L.get(),
               (R->ConstVal * 8 >= MaskWidth ? BitMask(MaskWidth, 0)
                                             : D << (R->ConstVal * 8)) &
                   allBytes(Bytes));
        return;
      }
      break;
    case NdOp::CONCAT: {
      // The high part above the low part.
      const uint16_t Low = exprBytes(*R);
      if (!Low || !integer(R))
        break;
      demand(R.get(), D & allBytes(Low));
      demand(L.get(), Low * 8 < MaskWidth ? D.lshr(Low * 8) & allBytes(Bytes)
                                          : BitMask(MaskWidth, 0));
      return;
    }
    case NdOp::INT_AND:
      // A bit the other operand holds zero for certain is no bit of this
      // one: one a constant mask clears, or one a zero extension adds.
      if (!Constant(L))
        demand(L.get(), D & allBytes(Bytes) & maybeNonzero(*R));
      if (!Constant(R))
        demand(R.get(), D & allBytes(exprBytes(*R)) & maybeNonzero(*L));
      return;
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
      demand(L.get(), D & allBytes(Bytes));
      demand(R.get(), D & allBytes(exprBytes(*R)));
      return;
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
      // A comparison is zero or one: only its lowest bit reads its operands.
      if (!D[0])
        return;
      break;
    case NdOp::INT_MULT:
      // An exact same-width power-of-two product is a left shift. General
      // carry demand would keep every lower predicate bit alive even when
      // the consumer reads only higher fields of a packed word.
      for (unsigned I = 0; I != 2; ++I) {
        const auto &Factor = E.Operands[I];
        const auto &Value = E.Operands[1 - I];
        if (!exprBytes(E) || !Constant(Factor) || !Factor->Operands.empty() ||
            !integer(Factor) || !integer(Value) ||
            exprBytes(*Factor) != exprBytes(E) ||
            exprBytes(*Value) != exprBytes(E))
          continue;
        const BitMask Scale =
            nonzeroBytes(Factor->ConstVal, exprBytes(E), MaskWidth);
        if (!Scale.isPowerOf2())
          continue;
        demand(Value.get(),
               leftShiftSource(D, Scale.countr_zero(), exprBytes(*Value)));
        return;
      }
      [[fallthrough]];
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
      demand(L.get(), carryFill(D) & allBytes(Bytes));
      demand(R.get(), carryFill(D) & allBytes(exprBytes(*R)));
      return;
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
    case NdOp::INT_ASHR: {
      // A shift by amounts its count can take reads the bytes it moves into
      // a demanded one under any of them.
      llvm::SmallVector<uint64_t, 2> Amounts;
      if (!shiftAmounts(*R, Amounts, 0))
        break;
      BitMask Source(MaskWidth, 0);
      for (const uint64_t Amount : Amounts)
        Source |=
            E.Op == NdOp::INT_LEFT
                ? leftShiftSource(D, Amount, Bytes)
                : rightShiftSource(D, Amount, Bytes, E.Op == NdOp::INT_ASHR);
      demand(L.get(), Source);
      if (!Constant(R))
        demandAll(R);
      return;
    }
    default:
      break;
    }
    demandAll(L);
    demandAll(R);
  }

  /// The amounts a shift count can take: a constant, or a register or
  /// temporary every assignment of which gives one.
  bool shiftAmounts(const HighExpr &Count, llvm::SmallVectorImpl<uint64_t> &Out,
                    unsigned Depth) const {
    if (Count.Kind == ExprKind::Const) {
      Out.push_back(Count.ConstVal);
      return true;
    }
    if (Depth > ::neverd::limits::ir::kHighDemandedBytesShiftAmountsDepthLimit)
      return false;
    // A conversion of one keeps its value within the converted width.
    if ((Count.Kind == ExprKind::Cast ||
         (Count.Kind == ExprKind::UnaryOp &&
          (Count.Op == NdOp::INT_ZEXT || Count.Op == NdOp::INT_SEXT))) &&
        Count.Operands.size() == 1 && Count.Operands[0]) {
      const size_t First = Out.size();
      if (!shiftAmounts(*Count.Operands[0], Out, Depth + 1))
        return false;
      if (const uint16_t Bytes = exprBytes(Count); Bytes && Bytes < 8)
        for (size_t I = First; I < Out.size(); ++I)
          Out[I] &= (uint64_t{1} << (8 * Bytes)) - 1;
      return true;
    }
    if (Count.Kind != ExprKind::Var || !readOnlyByUses(Count.Var))
      return false;
    const auto It = Definitions.find(highSourceLocalIdentity(Count.Var));
    if (It == Definitions.end() || It->second.Values.empty())
      return false;
    for (const HighExpr *Value : It->second.Values)
      if (!Value || !shiftAmounts(*Value, Out, Depth + 1))
        return false;
    return true;
  }

  /// An entry value of a register or flag the function neither receives as
  /// a parameter nor ever assigns, which the C prints as unknown.  So is a
  /// temporary nothing assigns: the bytes of an incoming register a partial
  /// write keeps where the register is no parameter (i386 `mov cx, imm`
  /// before any write of ECX), whose entry marker lowering drops.
  bool unknownLeaf(const HighExpr &E) const {
    if (E.Kind == ExprKind::Undef)
      return true;
    if (E.Kind != ExprKind::Var ||
        (E.Var.Kind != MedVar::Reg && E.Var.Kind != MedVar::Flag &&
         E.Var.Kind != MedVar::Temp) ||
        E.Var.SSAVer != 0 || E.Var.Id < 0 ||
        Definitions.count(highSourceLocalIdentity(E.Var)) ||
        isSyntheticEntryStackPointer(E.Var, Func, Architecture))
      return false;
    for (const HighParam &Param : Func.Params)
      if (Param.RegOff != kNoParamReg && E.Var.Kind == MedVar::Reg &&
          Param.RegOff == E.Var.RegOff)
        return false;
    return true;
  }

  void replaceUndemandedLeaves() {
    HighExprSet Seen;
    llvm::SmallVector<HighExpr *, 16> PendingNodes;
    const auto Zero = [](const ExprPtr &Leaf) {
      ExprPtr Value = HighExpr::makeConst(0, exprBytes(*Leaf));
      if (Leaf->Type)
        Value->Type = Leaf->Type;
      return Value;
    };
    const auto Replace = [&](ExprPtr &Slot) {
      if (!Slot || !unknownLeaf(*Slot) || !exprBytes(*Slot))
        return;
      const auto It = NodeDemand.find(Slot.get());
      if (It != NodeDemand.end() && !It->second.isZero())
        return;
      Slot = Zero(Slot);
    };
    const auto Enqueue = [&](const ExprPtr &E) {
      if (!E || (E->Operands.empty() && !E->IndirectTarget))
        return;
      // Each parent replaces its own operand slots, but a shared inner
      // expression needs only one visit, even when a cycle reaches it.
      if (E.use_count() == 1 || Seen.insert(E.get()).second)
        PendingNodes.push_back(E.get());
    };
    walkStmts(Func.Body, [&](HighStmt &S) {
      // A variable no use reads a byte of, defined as an unknown value
      // alone, which the C would otherwise omit and trap at each use.
      if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var &&
          readOnlyByUses(S.Dst->Var) && S.Val && unknownLeaf(*S.Val) &&
          exprBytes(*S.Val)) {
        const auto It = VarDemand.find(highSourceLocalIdentity(S.Dst->Var));
        if (It == VarDemand.end() || It->second.isZero())
          S.Val = Zero(S.Val);
      }
      forEachExpr(S, Enqueue);
      while (!PendingNodes.empty()) {
        HighExpr *E = PendingNodes.pop_back_val();
        for (ExprPtr &Operand : E->Operands) {
          Replace(Operand);
          Enqueue(Operand);
        }
        if (E->IndirectTarget) {
          Replace(E->IndirectTarget);
          Enqueue(E->IndirectTarget);
        }
      }
    });
  }

  /// The number \p E is, under integer conversions and views of its bits:
  /// none for an address. Every view it takes reads its first operand.
  static std::optional<uint64_t> numberValue(const HighExpr &E,
                                             unsigned Depth = 0) {
    if (Depth > ::neverd::limits::ir::kHighDemandedBytesMaxConstantMaskDepth ||
        !E.Type || E.Type->Kind != NdTypeKind::Int || !E.Type->Size ||
        E.Type->Size > 8)
      return std::nullopt;
    const uint64_t Mask = E.Type->Size == 8
                              ? ~uint64_t{0}
                              : (uint64_t{1} << (E.Type->Size * 8)) - 1;
    if (E.Kind == ExprKind::Const) {
      if (!E.Operands.empty() || E.AddressOwnerVA != InvalidVA ||
          isAddressProvenance(E.ConstProvenance))
        return std::nullopt;
      return E.ConstVal & Mask;
    }
    if (E.Operands.empty() || !E.Operands[0])
      return std::nullopt;
    const HighExpr &In = *E.Operands[0];
    const auto Value = numberValue(In, Depth + 1);
    if (!Value)
      return std::nullopt;
    const unsigned InBits = In.Type->Size * 8;
    const auto Widened = [&](bool Signed) {
      if (!Signed || InBits == 64)
        return *Value & Mask;
      const uint64_t Sign = uint64_t{1} << (InBits - 1);
      return ((*Value ^ Sign) - Sign) & Mask;
    };
    if (E.Kind == ExprKind::Cast || E.Kind == ExprKind::BitCast)
      return Widened(E.Kind == ExprKind::Cast && In.Type->IsSigned);
    if (E.Kind == ExprKind::UnaryOp &&
        (E.Op == NdOp::INT_ZEXT || E.Op == NdOp::INT_SEXT))
      return Widened(E.Op == NdOp::INT_SEXT);
    if (E.Kind == ExprKind::BinOp && E.Op == NdOp::SUBBYTES &&
        E.Operands.size() == 2 && E.Operands[1] &&
        E.Operands[1]->Kind == ExprKind::Const &&
        E.Operands[1]->ConstVal < In.Type->Size)
      return (*Value >> (E.Operands[1]->ConstVal * 8)) & Mask;
    return std::nullopt;
  }

  void projectDefinitions() {
    walkStmts(Func.Body, [&](HighStmt &S) {
      if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val ||
          S.Dst->Kind != ExprKind::Var || !readOnlyByUses(S.Dst->Var) ||
          !integer(S.Val) || !exprBytes(*S.Val) || exprBytes(*S.Val) > 8 ||
          exprBytes(*S.Dst) != exprBytes(*S.Val))
        return;
      const auto At = VarDemand.find(highSourceLocalIdentity(S.Dst->Var));
      if (At == VarDemand.end())
        return; // Ordinary DCE owns definitions without any readers.
      const auto Mask = At->second & allBytes(exprBytes(*S.Val));
      if (Mask == allBytes(exprBytes(*S.Val)))
        return;
      // A number reads nothing: projecting away bits it sets drops no work
      // and only prints another number, which is what no use reads of it.
      // Such a definition keeps the number it writes, its views taken.
      if (const auto Number = numberValue(*S.Val);
          Number && (*Number & Mask.getZExtValue()) != *Number) {
        if (S.Val->Kind != ExprKind::Const) {
          const HighExpr *Leaf = S.Val.get();
          while (Leaf->Kind != ExprKind::Const)
            Leaf = Leaf->Operands.front().get();
          auto Written = std::make_shared<HighExpr>(*Leaf);
          Written->ConstVal = *Number;
          Written->Type = S.Val->Type;
          S.Val = std::move(Written);
        }
        return;
      }
      S.Val = projectHighIntegerBits(S.Val, Mask.getZExtValue());
    });
  }
};

} // namespace

void zeroUndemandedUnknownBytes(HighFunc &Func, Arch Architecture) {
  if (Architecture == Arch::Unknown)
    return;
  DemandedBits(Func, Architecture).run();
}

} // namespace neverd
