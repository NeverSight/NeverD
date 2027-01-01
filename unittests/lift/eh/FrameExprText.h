//===- FrameExprText.h - Expressions over an x64 frame in short -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Print frame accesses and expressions in callback test diagnostics.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LIFT_EH_FRAMEEXPRTEXT_H
#define NEVERD_UNITTESTS_LIFT_EH_FRAMEEXPRTEXT_H

#include "SEHFilterValues.h"

#include "neverd/ir/high/HighIR.h"

#include "llvm/ADT/StringExtras.h"

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace neverd::high_body {

/// \p E in short: `[-32]` is the word 32 bytes below the stack pointer at
/// entry, and a colon stands before a width other than a register's.
inline std::string spelled(const ExprPtr &E) {
  if (!E)
    return "none";
  const auto Part = [&](size_t I) {
    const ExprPtr &Operand = E->Operands[I];
    const bool Whole =
        Operand->Operands.empty() || Operand->Kind == ExprKind::Load ||
        Operand->Kind == ExprKind::Call || Operand->Op == NdOp::ATOMIC_ADD;
    return Whole ? spelled(Operand) : "(" + spelled(Operand) + ")";
  };
  const auto Place = [&](const ExprPtr &Address, const TypeRef &Type) {
    const auto At = seh_filter::frameDistance(Address.get(), {}, Arch::X64);
    const std::string Width =
        Type->Size == 8 ? "" : ":" + std::to_string(Type->Size);
    const bool Plain = E->MemoryAddressSpace == NdMemoryAddressSpace::Default;
    return std::string(Plain ? "" : "gs:") + "[" +
           (At ? std::to_string(*At) : spelled(Address)) + "]" + Width;
  };
  switch (E->Kind) {
  case ExprKind::Const:
    return std::to_string(static_cast<int64_t>(E->ConstVal));
  case ExprKind::Var:
    return E->Var.Kind == MedVar::Param
               ? std::string(1, static_cast<char>('a' + E->Var.Id))
               : "v" + std::to_string(E->Var.Id);
  case ExprKind::Load:
    return Place(E->Operands[0], E->Type);
  case ExprKind::Store:
    return Place(E->Operands[0], E->Operands[1]->Type) + " = " +
           spelled(E->Operands[1]);
  case ExprKind::Call: {
    std::vector<std::string> Arguments;
    for (const ExprPtr &Argument : E->Operands)
      Arguments.push_back(spelled(Argument));
    return E->CallTarget + "(" + llvm::join(Arguments, ", ") + ")";
  }
  case ExprKind::BinOp:
    break;
  default:
    return "view of " + Part(0);
  }
  if (E->Op == NdOp::NOP)
    return spelled(E->Operands[0]) + ", " + spelled(E->Operands[1]);
  if (E->Op == NdOp::SELECT)
    return Part(0) + " ? " + Part(1) + " : " + Part(2);
  if (E->Op == NdOp::ATOMIC_ADD)
    return "add(" + spelled(E->Operands[0]) + ", " + spelled(E->Operands[1]) +
           ")";
  if (E->Op == NdOp::SUBBYTES)
    return Part(0) + ":" + std::to_string(E->Type->Size);
  static const std::map<NdOp, const char *> Names = {
      {NdOp::BOOL_AND, " && "},    {NdOp::BOOL_OR, " || "},
      {NdOp::INT_ADD, " + "},      {NdOp::INT_SUB, " - "},
      {NdOp::INT_EQUAL, " == "},   {NdOp::INT_LESS, " < "},
      {NdOp::INT_NOTEQUAL, " != "}};
  return Part(0) + Names.at(E->Op) + Part(1);
}

} // namespace neverd::high_body

#endif // NEVERD_UNITTESTS_LIFT_EH_FRAMEEXPRTEXT_H
