//===- X86TernaryLogic.h - Truth tables as bitwise operations --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// VPTERNLOG names a bitwise function of three inputs by its truth table.
/// Writes each of the 256 functions with the cheapest bitwise operations, so
/// `0x96` is `A ^ B ^ C` and not the sum of its four products.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_X86_X86TERNARYLOGIC_H
#define NEVERD_LIFT_X86_X86TERNARYLOGIC_H

#include "X86LiftDetail.h"

#include "neverd/ir/NdOps.h"
#include "neverd/lift/X86/X86Lifter.h"

#include "llvm/ADT/SmallVector.h"

#include <array>
#include <cstdint>
#include <utility>

namespace neverd {

/// How each function of three inputs is made from cheaper ones. A function is
/// its truth table: bit 4 * A + 2 * B + C is what it makes of those inputs.
class X86TernaryLogicPlans {
public:
  static constexpr uint8_t A = 0xf0, B = 0xcc, C = 0xaa;
  static constexpr uint8_t None = 0x00, All = 0xff;

  /// Operation of the functions Left and, for one of two operands, Right. An
  /// input and a constant have none.
  struct Step {
    NdOp Operation = NdOp::NOP;
    uint8_t Left = 0;
    uint8_t Right = 0;
  };

  static const X86TernaryLogicPlans &get() {
    static const X86TernaryLogicPlans Plans;
    return Plans;
  }
  const Step &operator[](uint8_t Function) const { return Steps[Function]; }

private:
  X86TernaryLogicPlans() {
    // The functions of each cost, cheapest first, each made of two cheaper
    // ones. An exclusive or costs more than an and with a complement, which
    // leaves a choice between two inputs by the third as (A & B) | (~A & C).
    struct Joining {
      NdOp Operation;
      unsigned Cost;
    };
    constexpr unsigned NotCost = 1;
    constexpr Joining Joinings[] = {
        {NdOp::INT_OR, 2}, {NdOp::INT_AND, 2}, {NdOp::INT_XOR, 3}};
    std::array<bool, 256> Known{};
    llvm::SmallVector<llvm::SmallVector<uint8_t, 64>, 16> ByCost(1);
    unsigned Left = 256;
    const auto Add = [&](uint8_t Function, Step How) {
      if (std::exchange(Known[Function], true))
        return;
      Steps[Function] = How;
      ByCost.back().push_back(Function);
      --Left;
    };
    for (const uint8_t Given : {A, B, C, None, All})
      Add(Given, {});
    while (Left) {
      const unsigned Cost = ByCost.size();
      ByCost.emplace_back();
      for (const uint8_t F : ByCost[Cost - NotCost])
        Add(static_cast<uint8_t>(~F), {NdOp::INT_NOT, F, 0});
      for (const Joining &Join : Joinings) {
        if (Cost < Join.Cost)
          continue;
        const unsigned Rest = Cost - Join.Cost;
        for (unsigned Of = 0; 2 * Of <= Rest; ++Of)
          for (const uint8_t F : ByCost[Of])
            for (const uint8_t G : ByCost[Rest - Of]) {
              const unsigned Made = Join.Operation == NdOp::INT_OR    ? F | G
                                    : Join.Operation == NdOp::INT_AND ? F & G
                                                                      : F ^ G;
              Add(static_cast<uint8_t>(Made), {Join.Operation, F, G});
            }
      }
    }
  }

  std::array<Step, 256> Steps;
};

/// What the function \p TruthTable makes of \p Inputs, A, B and C, all of one
/// size. An input the function does not depend on is not read.
inline NdVar emitX86TernaryLogic(X86Lifter::LiftState &S,
                                 const std::array<NdVar, 3> &Inputs,
                                 uint8_t TruthTable) {
  using Plans = X86TernaryLogicPlans;
  const uint16_t Size = Inputs[0].Size;
  llvm::SmallVector<std::pair<uint8_t, NdVar>, 12> Made = {
      {Plans::A, Inputs[0]},
      {Plans::B, Inputs[1]},
      {Plans::C, Inputs[2]},
      {Plans::None, NdVar::cst(0, Size)}};
  const auto Make = [&](auto &Self, uint8_t Function) -> NdVar {
    for (const auto &[Known, Var] : Made)
      if (Known == Function)
        return Var;
    NdVar Result;
    if (Function == Plans::All) {
      Result = emitByteSplat(S, Size, Plans::All);
    } else {
      const Plans::Step &How = Plans::get()[Function];
      const NdVar Left = Self(Self, How.Left);
      if (How.Operation == NdOp::INT_NOT) {
        Result = S.makeTemp(Size);
        S.emit(NdOp::INT_NOT, Result, {Left});
      } else {
        const NdVar Right = Self(Self, How.Right);
        Result = S.makeTemp(Size);
        S.emit(How.Operation, Result, {Left, Right});
      }
    }
    Made.emplace_back(Function, Result);
    return Result;
  };
  return Make(Make, TruthTable);
}

} // namespace neverd

#endif // NEVERD_LIFT_X86_X86TERNARYLOGIC_H
