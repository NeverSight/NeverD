//===- AArch64RegisterBitTransferTests.cpp - Scalar bit provenance --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/AArch64/AArch64RegisterCopy.h"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace {
using Transfer = neverd::aarch64::RegisterBitTransfer;
using Expression = Transfer::Expression;

// Each bit in the truth table is one valuation. Two unknown operands vary
// independently, even though neither carries a signing origin.
enum Variable {
  First,
  Second,
  UnknownLeft,
  UnknownRight,
  Condition,
  Variables
};

constexpr uint32_t values(Variable V) {
  uint32_t Result = 0;
  for (unsigned I = 0; I < (1u << Variables); ++I)
    if (I & (1u << V))
      Result |= uint32_t(1) << I;
  return Result;
}

TEST(AArch64RegisterBitTransfer, ClassifiesEverySingleOriginBitExpression) {
  struct Input {
    int Symbol;
    uint32_t Values;
  };
  constexpr Input Known[] = {
      {-Expression::Literal, 0},    {Expression::Literal, UINT32_MAX},
      {First + 1, values(First)},   {-(First + 1), ~values(First)},
      {Second + 1, values(Second)}, {-(Second + 1), ~values(Second)}};
  const auto Inputs = [&](Variable Unknown) {
    std::array<Input, std::size(Known) + 1> Result;
    std::copy(std::begin(Known), std::end(Known), Result.begin());
    Result.back() = {0, values(Unknown)};
    return Result;
  };
  for (const auto Op : {Transfer::Copy, Transfer::Select, Transfer::And,
                        Transfer::Or, Transfer::Xor})
    for (bool Invert : {false, true})
      for (const auto A : Inputs(UnknownLeft))
        for (const auto B : Inputs(UnknownRight)) {
          const uint32_t L = A.Values, R = Invert ? ~B.Values : B.Values;
          uint32_t Table = L;
          switch (Op) {
          case Transfer::Copy:
            break;
          case Transfer::Select:
            Table = (values(Condition) & L) | (~values(Condition) & R);
            break;
          case Transfer::And:
            Table &= R;
            break;
          case Transfer::Or:
            Table |= R;
            break;
          case Transfer::Xor:
            Table ^= R;
            break;
          }
          int Expected = 0;
          for (const auto K : Known)
            if (K.Values == Table)
              Expected = K.Symbol;
          const Expression E{Op, {Transfer::First}, {Transfer::Second}, Invert};
          const auto V = E.evaluate(A.Symbol, B.Symbol);
          ASSERT_EQ(V.Symbol, Expected)
              << int(Op) << ' ' << Invert << ' ' << A.Symbol << ' ' << B.Symbol;
          if (Expected && std::abs(Expected) != Expression::Literal) {
            ASSERT_TRUE(V.Witness.From == Transfer::First ||
                        V.Witness.From == Transfer::Second);
            const int Source =
                V.Witness.From == Transfer::First ? A.Symbol : B.Symbol;
            EXPECT_EQ(std::abs(Expected), std::abs(Source));
          }
        }
}
} // namespace
