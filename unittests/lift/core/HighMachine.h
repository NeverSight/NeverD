//===- HighMachine.h - Runs HighIR expressions in tests ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Evaluates HighIR expressions on the variables, the memory and the routines
/// a test gives them.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LIFT_CORE_HIGHMACHINE_H
#define NEVERD_UNITTESTS_LIFT_CORE_HIGHMACHINE_H

#include "gtest/gtest.h"

#include "neverd/ir/high/HighIR.h"

#include "llvm/Support/MathExtras.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace neverd::high_body {

class HighMachine {
public:
  /// Runs what C puts in no order from its last part to its first.
  bool Backwards = false;

  virtual ~HighMachine() = default;

  uint64_t value(const ExprPtr &E) {
    return truncated(evaluated(*E), E->Type->Size);
  }

  static uint64_t truncated(uint64_t Value, uint16_t Size) {
    return Size >= sizeof(Value) ? Value
                                 : Value & ((uint64_t{1} << (8 * Size)) - 1);
  }

protected:
  virtual uint64_t variable(const HighExpr &E) = 0;
  virtual uint64_t load(uint64_t Address, uint16_t Size) = 0;
  virtual void store(uint64_t Address, uint64_t Value, uint16_t Size) = 0;
  virtual uint64_t call(const HighExpr &E,
                        const std::vector<uint64_t> &Arguments) = 0;

private:
  std::vector<uint64_t> all(const HighExpr &E) {
    std::vector<uint64_t> Parts(E.Operands.size());
    for (size_t I = 0; I < Parts.size(); ++I) {
      const size_t Part = Backwards ? Parts.size() - 1 - I : I;
      Parts[Part] = value(E.Operands[Part]);
    }
    return Parts;
  }

  uint64_t evaluated(const HighExpr &E) {
    switch (E.Kind) {
    case ExprKind::Const:
      return E.ConstVal;
    case ExprKind::Var:
      return variable(E);
    case ExprKind::Load:
      return load(value(E.Operands[0]), E.Type->Size);
    case ExprKind::Store: {
      const std::vector<uint64_t> Parts = all(E);
      store(Parts[0], Parts[1], E.Operands[1]->Type->Size);
      return Parts[1];
    }
    case ExprKind::Call:
      return call(E, all(E));
    case ExprKind::UnaryOp:
    case ExprKind::Cast:
    case ExprKind::BitCast: {
      const uint64_t Value = value(E.Operands[0]);
      if (E.Kind == ExprKind::UnaryOp && E.Op == NdOp::BOOL_NOT)
        return !Value;
      const TypeRef &From = E.Operands[0]->Type;
      const bool Signed =
          E.Kind == ExprKind::UnaryOp ? E.Op == NdOp::INT_SEXT : From->IsSigned;
      return Signed ? llvm::SignExtend64(Value, 8 * From->Size) : Value;
    }
    case ExprKind::BinOp:
      return computed(E);
    default:
      ADD_FAILURE() << "an expression of kind " << static_cast<int>(E.Kind);
      return 0;
    }
  }

  uint64_t computed(const HighExpr &E) {
    if (E.Op == NdOp::SELECT)
      return value(E.Operands[value(E.Operands[0]) ? 1 : 2]);
    if (E.Op == NdOp::NOP || E.Op == NdOp::BOOL_AND || E.Op == NdOp::BOOL_OR) {
      const uint64_t First = value(E.Operands[0]);
      if (E.Op != NdOp::NOP && (First != 0) == (E.Op == NdOp::BOOL_OR))
        return First != 0;
      const uint64_t Then = value(E.Operands[1]);
      return E.Op == NdOp::NOP ? Then : Then != 0;
    }
    const std::vector<uint64_t> Parts = all(E);
    const unsigned Bits = 8 * E.Operands[0]->Type->Size;
    switch (E.Op) {
    case NdOp::ATOMIC_ADD: {
      const uint64_t Old = load(Parts[0], E.Type->Size);
      store(Parts[0], truncated(Old + Parts[1], E.Type->Size), E.Type->Size);
      return Old;
    }
    case NdOp::INT_ADD:
      return Parts[0] + Parts[1];
    case NdOp::INT_SUB:
      return Parts[0] - Parts[1];
    case NdOp::INT_AND:
      return Parts[0] & Parts[1];
    case NdOp::SUBBYTES:
      return Parts[0] >> (8 * Parts[1]);
    case NdOp::INT_EQUAL:
      return Parts[0] == Parts[1];
    case NdOp::INT_NOTEQUAL:
      return Parts[0] != Parts[1];
    case NdOp::INT_LESS:
      return Parts[0] < Parts[1];
    case NdOp::INT_SLESS:
      return llvm::SignExtend64(Parts[0], Bits) <
             llvm::SignExtend64(Parts[1], Bits);
    default:
      ADD_FAILURE() << "operation " << static_cast<int>(E.Op);
      return 0;
    }
  }
};

} // namespace neverd::high_body

#endif // NEVERD_UNITTESTS_LIFT_CORE_HIGHMACHINE_H
