//===- GuardExpression.h - Exact guard replay partitions --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
// Internal immutable guard syntax and exact finite-window replay partitions.
// This partition never replaces the all-domain guard proof.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_IR_LOW_JUMPTABLE_GUARDEXPRESSION_H
#define NEVERD_IR_LOW_JUMPTABLE_GUARDEXPRESSION_H

#include "neverd/ir/NdOps.h"
#include "neverd/symbolic/SymExpr.h"

#include "llvm/Support/MathExtras.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::guard_detail {

struct GuardExpr;
using GuardExprPtr = std::shared_ptr<const GuardExpr>;

struct GuardExpr {
  enum class Kind : uint8_t { Constant, Index, Operation } K;
  uint16_t Size = 0;
  uint64_t Constant = 0;
  NdOp Opcode = NdOp::NOP;
  std::vector<GuardExprPtr> Inputs;
  bool ContainsIndex = false;
};

inline uint64_t guardIndexMask(uint16_t Size) {
  return Size >= sizeof(uint64_t) ? std::numeric_limits<uint64_t>::max()
                                  : (uint64_t(1) << (unsigned(Size) * 8u)) - 1;
}

// A modular affine index has slope +1 or -1 at the index's original width.
// Restrict this summary to width-preserving operations: a narrowed index can
// wrap repeatedly within the discovery window and needs the ordinary replay.
struct GuardAffineIndex {
  uint16_t Size;
  bool Negative;
  uint64_t Offset;
};

inline std::optional<GuardAffineIndex>
guardAffineIndex(const GuardExprPtr &Expr) {
  if (!Expr || Expr->Size == 0 || Expr->Size > sizeof(uint64_t))
    return std::nullopt;
  if (Expr->K == GuardExpr::Kind::Index)
    return GuardAffineIndex{Expr->Size, false, 0};
  if (Expr->K != GuardExpr::Kind::Operation)
    return std::nullopt;
  if (Expr->Opcode == NdOp::COPY && Expr->Inputs.size() == 1 &&
      Expr->Inputs[0]->Size == Expr->Size)
    return guardAffineIndex(Expr->Inputs[0]);
  if ((Expr->Opcode != NdOp::INT_ADD && Expr->Opcode != NdOp::INT_SUB) ||
      Expr->Inputs.size() != 2 || Expr->Inputs[0]->Size != Expr->Size ||
      Expr->Inputs[1]->Size != Expr->Size)
    return std::nullopt;
  for (unsigned I = 0; I != 2; ++I) {
    const auto &Constant = Expr->Inputs[1 - I];
    if (Constant->K != GuardExpr::Kind::Constant)
      continue;
    auto Affine = guardAffineIndex(Expr->Inputs[I]);
    if (!Affine)
      continue;
    if (Expr->Opcode == NdOp::INT_ADD)
      Affine->Offset += Constant->Constant;
    else if (I == 0)
      Affine->Offset -= Constant->Constant;
    else {
      Affine->Negative = !Affine->Negative;
      Affine->Offset = Constant->Constant - Affine->Offset;
    }
    Affine->Offset &= guardIndexMask(Affine->Size);
    return Affine;
  }
  return std::nullopt;
}

// These are exact change points of a guard's truth value, not samples from
// which monotonicity is assumed. A comparison of an affine index and a literal
// can change only at the literal, the unsigned wrap, or the signed boundary.
// Include both sides of each point for either slope and strict/inclusive ops.
// Boolean compositions inherit the union. Unsupported syntax falls back to
// evaluating every index; the full-domain solver proof is still mandatory.
inline bool guardChangePoints(const GuardExprPtr &Expr, uint64_t LastSample,
                              std::vector<uint64_t> &Points) {
  if (!Expr || Expr->Size == 0 || Expr->Size > sizeof(uint64_t))
    return false;
  auto Add = [&](uint64_t Point) {
    if (Point <= LastSample)
      Points.push_back(Point);
  };
  if (!Expr->ContainsIndex)
    return true;
  if (Expr->K == GuardExpr::Kind::Index) {
    if (LastSample > guardIndexMask(Expr->Size))
      return false;
    Add(1);
    return true;
  }
  if (Expr->K != GuardExpr::Kind::Operation)
    return false;
  switch (Expr->Opcode) {
  case NdOp::BOOL_NOT:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
    if (Expr->Inputs.size() != (Expr->Opcode == NdOp::BOOL_NOT ? 1u : 2u))
      return false;
    for (const auto &Input : Expr->Inputs)
      if (!guardChangePoints(Input, LastSample, Points))
        return false;
    return true;
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
    break;
  default:
    return false;
  }
  if (Expr->Inputs.size() != 2)
    return false;
  for (unsigned I = 0; I != 2; ++I) {
    const auto &Constant = Expr->Inputs[1 - I];
    if (Constant->K != GuardExpr::Kind::Constant)
      continue;
    auto Affine = guardAffineIndex(Expr->Inputs[I]);
    if (!Affine || Constant->Size != Affine->Size ||
        LastSample > guardIndexMask(Affine->Size))
      continue;
    const uint64_t Sign = uint64_t(1) << (unsigned(Affine->Size) * 8u - 1);
    for (uint64_t Value : {uint64_t(0), Constant->Constant, Sign}) {
      const uint64_t Point =
          (Affine->Negative ? Affine->Offset - Value : Value - Affine->Offset) &
          guardIndexMask(Affine->Size);
      Add(Point);
      if (Point != std::numeric_limits<uint64_t>::max())
        Add(Point + 1);
    }
    return true;
  }
  return false;
}

// Unsigned CMP can reach the table on !(no borrow && nonzero).
// Match both flags against the same full-width selector and limit:
// !(x >= k && x - k != 0) iff x < k + 1. Modular subtraction is
// zero precisely at k. The successor must fit the selector as well.
// This inspects a fixed number of nodes and retains no solver state.
inline bool matchesUnsignedPrefix(const symbolic::SymContext &Ctx,
                                  symbolic::SymRef Index,
                                  symbolic::SymRef Predicate, uint32_t Prefix) {
  using symbolic::SymOp;
  if (!Index || !Predicate || !Prefix || !Ctx.isVar(Index) ||
      Ctx.width(Index) > std::numeric_limits<uint64_t>::digits ||
      !llvm::isUIntN(Ctx.width(Index), Prefix) ||
      Ctx.op(Predicate) != SymOp::Not)
    return false;
  const auto Both = Ctx.operand(Predicate, 0);
  if (Ctx.op(Both) != SymOp::And || Ctx.numOperands(Both) != 2)
    return false;
  const auto A = Ctx.operand(Both, 0);
  const auto B = Ctx.operand(Both, 1);
  if (Ctx.op(A) != SymOp::Not || Ctx.op(B) != SymOp::Not)
    return false;
  auto Less = Ctx.operand(A, 0);
  auto Equal = Ctx.operand(B, 0);
  if (Ctx.op(Less) == SymOp::Eq)
    std::swap(Less, Equal);
  if (Ctx.op(Less) != SymOp::Ult || Ctx.operand(Less, 0) != Index ||
      Ctx.op(Equal) != SymOp::Eq)
    return false;
  const auto Limit = Ctx.operand(Less, 1);
  if (!Ctx.isConst(Limit) || Ctx.constValue(Limit) != Prefix - 1)
    return false;
  auto Sum = Ctx.operand(Equal, 0);
  auto Zero = Ctx.operand(Equal, 1);
  if (Ctx.isConst(Sum))
    std::swap(Sum, Zero);
  if (!Ctx.isConstZero(Zero) || Ctx.op(Sum) != SymOp::Add ||
      Ctx.numOperands(Sum) != 2)
    return false;
  auto Delta = Ctx.operand(Sum, 0);
  auto Value = Ctx.operand(Sum, 1);
  if (Value != Index)
    std::swap(Delta, Value);
  return Value == Index && Ctx.isConst(Delta) &&
         Ctx.constValue(Delta) == -Ctx.constValue(Limit);
}

} // namespace neverd::guard_detail
#endif
