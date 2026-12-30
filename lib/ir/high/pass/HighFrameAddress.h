//===- HighFrameAddress.h - Entry-relative frame addresses ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recognize frame addresses through constant arithmetic and aliases proved
/// by a caller in its own variable namespace.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_FRAMEADDRESS_H
#define NEVERD_IR_HIGH_FRAMEADDRESS_H

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/Support/MathExtras.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::high_detail {
/// Dead-store cleanup retains empty blocks as address/label anchors. They do
/// not end an entry address prefix, but must remain in the statement stream.
inline bool isEmptyBlockAnchor(const HighStmt &S) {
  if (S.Kind != StmtKind::Block || !S.Body.empty() || !S.ElseBody.empty() ||
      !S.Cases.empty() || !S.DefaultBody.empty() || !S.EHClauseBodies.empty() ||
      !S.EHClauses.empty() || S.IsPhiCopy ||
      S.MemoryOrdering != NdMemoryOrdering::None ||
      S.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  bool Empty = true;
  forEachExpr(S, [&](const ExprPtr &) { Empty = false; });
  return Empty;
}

/// A bounded arithmetic offset from the synthetic entry stack pointer, given
/// the offset \p VariableOffset knows for a variable at a recursion depth.
/// The caller must separately check the access width and private frame bounds,
/// and prove that each variable evaluates to the same immutable frame address
/// at every use.
inline std::optional<int64_t> frameAddressOffsetFrom(
    const HighExpr *E, Arch Architecture, size_t &Budget, unsigned Depth,
    llvm::function_ref<std::optional<int64_t>(const MedVar &, unsigned)>
        VariableOffset) {
  const unsigned AddressBytes =
      getTargetRegInfo(Architecture).addressRegisterBytes();
  if (!E || !E->Type || E->Type->Size != AddressBytes ||
      E->MemoryOrdering != NdMemoryOrdering::None ||
      E->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Depth > ::neverd::limits::ir::kHighFrameAddressOffsetDepthLimit ||
      !Budget)
    return std::nullopt;
  --Budget;
  if (VariableOffset && E->Kind == ExprKind::Var && E->Var.Size == AddressBytes)
    if (const auto Known = VariableOffset(E->Var, Depth))
      return Known;
  // A signedness view of the full address register does not alter its address.
  // N32 stores four-byte pointers but computes frame addresses in eight bytes.
  // Keep widening and truncating conversions outside this proof.
  if ((E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast) &&
      E->IntrinsicId == Intrinsic::None && E->IntrinsicOutputs.empty() &&
      !E->IndirectTarget && E->Type->Kind == NdTypeKind::Int &&
      E->Operands.size() == 1 && E->Operands[0] && E->Operands[0]->Type &&
      E->Operands[0]->Type->Kind == NdTypeKind::Int &&
      E->Operands[0]->Type->Size == AddressBytes &&
      (E->Kind == ExprKind::BitCast ||
       (E->CastTo && E->CastTo->Kind == NdTypeKind::Int &&
        E->CastTo->Size == AddressBytes &&
        E->CastTo->IsSigned == E->Type->IsSigned)))
    return frameAddressOffsetFrom(E->Operands[0].get(), Architecture, Budget,
                                  Depth + 1, VariableOffset);
  if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
      (E->Op != NdOp::INT_ADD && E->Op != NdOp::INT_SUB))
    return std::nullopt;
  const bool Swapped = E->Op == NdOp::INT_ADD && E->Operands[0] &&
                       E->Operands[0]->Kind == ExprKind::Const;
  const auto &BaseExpr = E->Operands[Swapped ? 1 : 0];
  const auto &OffsetExpr = E->Operands[Swapped ? 0 : 1];
  if (!OffsetExpr || OffsetExpr->Kind != ExprKind::Const || !OffsetExpr->Type ||
      !OffsetExpr->Type->Size || OffsetExpr->Type->Size > AddressBytes)
    return std::nullopt;
  // A narrow constant holds its value zero- or sign-extended: i386's
  // `add esp, -12` carries 0xFFFFFFFFFFFFFFF4. Other high bits are not a value.
  const unsigned OffsetBits = OffsetExpr->Type->Size * 8;
  if (!llvm::isUIntN(OffsetBits, OffsetExpr->ConstVal) &&
      !llvm::isIntN(OffsetBits, int64_t(OffsetExpr->ConstVal)))
    return std::nullopt;
  const auto Base = frameAddressOffsetFrom(BaseExpr.get(), Architecture, Budget,
                                           Depth + 1, VariableOffset);
  if (!Base)
    return std::nullopt;
  const int64_t Delta = AddressBytes == 4
                            ? int64_t(int32_t(OffsetExpr->ConstVal))
                            : int64_t(OffsetExpr->ConstVal);
  int64_t Result;
  if (E->Op == NdOp::INT_ADD ? llvm::AddOverflow(*Base, Delta, Result)
                             : llvm::SubOverflow(*Base, Delta, Result))
    return std::nullopt;
  if (AddressBytes == 4 && Result != int64_t(int32_t(Result)))
    return std::nullopt;
  return Result;
}

/// For a function's ordinary statements its synthetic entry stack pointer
/// is the origin, before any aliases the caller supplies.
inline std::optional<int64_t> frameAddressOffsetFrom(
    const ExprPtr &E, const HighFunc &Func, Arch Architecture, size_t &Budget,
    unsigned Depth,
    llvm::function_ref<std::optional<int64_t>(const MedVar &, unsigned)>
        VariableOffset) {
  return frameAddressOffsetFrom(
      E.get(), Architecture, Budget, Depth,
      [&](const MedVar &V, unsigned At) -> std::optional<int64_t> {
        if (isSyntheticEntryStackPointer(V, Func, Architecture))
          return 0;
        return VariableOffset ? VariableOffset(V, At) : std::nullopt;
      });
}

/// The same offset through expressions \p Alias supplies for variables.
inline std::optional<int64_t>
frameAddressOffset(const ExprPtr &E, const HighFunc &Func, Arch Architecture,
                   size_t &Budget, unsigned Depth = 0,
                   llvm::function_ref<ExprPtr(const MedVar &)> Alias = {}) {
  const auto Through = [&](const MedVar &V,
                           unsigned At) -> std::optional<int64_t> {
    if (ExprPtr Value = Alias(V))
      return frameAddressOffset(Value, Func, Architecture, Budget, At + 1,
                                Alias);
    return std::nullopt;
  };
  if (!Alias)
    return frameAddressOffsetFrom(E, Func, Architecture, Budget, Depth, {});
  return frameAddressOffsetFrom(E, Func, Architecture, Budget, Depth, Through);
}

// Earlier pipeline consumers still operate on MedIR SSA identities. Source
// passes supply their own resolver after renaming, using source-local identity.
inline std::optional<int64_t>
frameAddressOffset(const ExprPtr &E, const HighFunc &Func, Arch Architecture,
                   size_t &Budget, unsigned Depth,
                   const VarKeyMap<ExprPtr> *Aliases) {
  const auto Alias = [&](const MedVar &V) -> ExprPtr {
    if (!Aliases)
      return nullptr;
    const auto It = Aliases->find(varKey(V));
    return It == Aliases->end() ? nullptr : It->second;
  };
  return frameAddressOffset(E, Func, Architecture, Budget, Depth, Alias);
}
} // namespace neverd::high_detail
#endif
