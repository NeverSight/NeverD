//===- MedConstantDivisionTests.cpp - Constant division proofs ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedConstantDivision.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/APInt.h"
#include "llvm/Support/DivisionByConstantInfo.h"

#include <cstdint>
#include <gtest/gtest.h>
#include <optional>
#include <random>
#include <vector>

using namespace neverd::constant_division;
using llvm::APInt;

namespace {

APInt wide(const APInt &V, bool Signed) {
  return Signed ? V.sext(kBits) : V.zext(kBits);
}

/// C's x / d and x % d.
int64_t quotient(int64_t X, int64_t D) { return X / D; }
int64_t remainder(int64_t X, int64_t D) { return X % D; }

/// LLVM's unsigned recipe for \p D at \p Bits, as instruction selection
/// emits it, read as a Form: srl by PreShift, the high half of the product
/// with Magic, the add-indicator's ((x - q) >> 1) + q, srl by PostShift.
std::optional<Form> unsignedRecipe(unsigned Bits, uint64_t D) {
  const llvm::UnsignedDivisionByConstantInfo Magic =
      llvm::UnsignedDivisionByConstantInfo::get(APInt(Bits, D));
  if (Magic.Widen)
    return std::nullopt;
  const Form X = leaf();
  std::optional<Form> Q = floorShift(X, Magic.PreShift);
  if (Q)
    Q = floorShift(scale(*Q, wide(Magic.Magic, false)), Bits);
  // floor((x - q) / 2) + q is floor((x + q) / 2) for whole x and q.
  if (Q && Magic.IsAdd) {
    std::optional<Form> Sum = add(X, *Q);
    Q = Sum ? floorShift(*Sum, 1) : std::nullopt;
  }
  if (Q)
    Q = floorShift(*Q, Magic.PostShift);
  return Q;
}

/// The same recipe on machine words, to check the reading above.
uint64_t unsignedRecipeValue(unsigned Bits, uint64_t D, uint64_t X) {
  const llvm::UnsignedDivisionByConstantInfo Magic =
      llvm::UnsignedDivisionByConstantInfo::get(APInt(Bits, D));
  const APInt N(Bits, X);
  APInt Q = N.lshr(Magic.PreShift);
  Q = (Q.zext(2 * Bits) * Magic.Magic.zext(2 * Bits)).lshr(Bits).trunc(Bits);
  if (Magic.IsAdd)
    Q = (N - Q).lshr(1) + Q;
  return Q.lshr(Magic.PostShift).getZExtValue();
}

/// LLVM's signed recipe for \p D at \p Bits: the high half of the signed
/// product, plus or less x where the multiplier's sign differs from the
/// divisor's, sra, then the quotient's sign bit added.  Powers of two take
/// sra(x, Bits - 1) logically shifted down to the rounding addend.
std::optional<Form> signedRecipe(unsigned Bits, int64_t D) {
  const Form X = leaf();
  const APInt Low = wide(APInt::getSignedMinValue(Bits), true);
  const APInt High = wide(APInt::getSignedMaxValue(Bits), true);
  const uint64_t Magnitude = D < 0 ? uint64_t(0) - uint64_t(D) : uint64_t(D);
  if ((Magnitude & (Magnitude - 1)) == 0) {
    const unsigned K = llvm::countr_zero(Magnitude);
    std::optional<Form> Negative = negative(X, Low, High);
    if (!Negative)
      return std::nullopt;
    // srl(sra(x, Bits - 1), Bits - K) is 2^K - 1 below zero.
    Form Addend = scale(*Negative, number(int64_t((uint64_t(1) << K) - 1)));
    std::optional<Form> Sum = add(X, Addend);
    std::optional<Form> Q = Sum ? floorShift(*Sum, K) : std::nullopt;
    if (Q && D < 0)
      Q = scale(*Q, number(-1));
    return Q;
  }
  const llvm::SignedDivisionByConstantInfo Magic =
      llvm::SignedDivisionByConstantInfo::get(APInt(Bits, D, true));
  std::optional<Form> Q = floorShift(scale(X, wide(Magic.Magic, true)), Bits);
  if (Q && D > 0 && Magic.Magic.isNegative())
    Q = add(*Q, X);
  if (Q && D < 0 && Magic.Magic.isStrictlyPositive())
    Q = add(*Q, scale(X, number(-1)));
  if (Q)
    Q = floorShift(*Q, Magic.ShiftAmount);
  if (!Q)
    return std::nullopt;
  std::optional<Form> Sign = negative(*Q, Low, High);
  return Sign ? add(*Q, *Sign) : std::nullopt;
}

int64_t signedRecipeValue(unsigned Bits, int64_t D, int64_t X) {
  const APInt N(Bits, X, true);
  const uint64_t Magnitude = D < 0 ? uint64_t(0) - uint64_t(D) : uint64_t(D);
  if ((Magnitude & (Magnitude - 1)) == 0) {
    const unsigned K = llvm::countr_zero(Magnitude);
    APInt Q = (N + N.ashr(Bits - 1).lshr(Bits - K)).ashr(K);
    if (D < 0)
      Q = -Q;
    return Q.getSExtValue();
  }
  const llvm::SignedDivisionByConstantInfo Magic =
      llvm::SignedDivisionByConstantInfo::get(APInt(Bits, D, true));
  APInt Q =
      (N.sext(2 * Bits) * Magic.Magic.sext(2 * Bits)).ashr(Bits).trunc(Bits);
  if (D > 0 && Magic.Magic.isNegative())
    Q += N;
  if (D < 0 && Magic.Magic.isStrictlyPositive())
    Q -= N;
  Q = Q.ashr(Magic.ShiftAmount);
  Q += Q.lshr(Bits - 1);
  return Q.getSExtValue();
}

/// Dividends to read a recipe at where all of them are too many.
std::vector<int64_t> samples(unsigned Bits, bool Signed, int64_t D,
                             std::mt19937_64 &Random) {
  const APInt Min = Signed ? APInt::getSignedMinValue(Bits) : APInt(Bits, 0);
  const APInt Max =
      Signed ? APInt::getSignedMaxValue(Bits) : APInt::getMaxValue(Bits);
  // Every sample wraps at the width, as the machine's words do.
  const auto Value = [&](uint64_t Raw) {
    const APInt V(Bits, Raw);
    return Signed ? V.getSExtValue() : int64_t(V.getZExtValue());
  };
  const uint64_t Divisor = uint64_t(D);
  std::vector<int64_t> Out = {0,
                              1,
                              Value(Max.getZExtValue()),
                              Value(Max.getZExtValue() - 1),
                              Value(Divisor),
                              Value(Divisor - 1),
                              Value(Divisor + 1)};
  if (Signed)
    Out.insert(Out.end(),
               {-1, Value(Min.getZExtValue()), Value(Min.getZExtValue() + 1),
                Value(uint64_t(0) - Divisor), Value(uint64_t(1) - Divisor)});
  for (int I = 0; I < 64; ++I)
    Out.push_back(Value(Random()));
  return Out;
}

/// Every x of [Low, High], or samples where there are too many.
template <typename Check>
void eachDividend(int64_t Low, int64_t High, Check &&Body) {
  for (int64_t X = Low; X <= High; ++X)
    Body(X);
}

} // namespace

TEST(MedConstantDivision, EveryUnsignedDivisorOfEightAndSixteenBitsIsProved) {
  for (unsigned Bits : {8u, 16u}) {
    const uint64_t Top = (uint64_t(1) << Bits) - 1;
    for (uint64_t D = 2; D <= Top; ++D) {
      SCOPED_TRACE(testing::Message() << Bits << " bits, d " << D);
      if (Bits == 8)
        for (uint64_t X = 0; X <= Top; ++X)
          ASSERT_EQ(unsignedRecipeValue(Bits, D, X), X / D) << X;
      const std::optional<Form> Q = unsignedRecipe(Bits, D);
      ASSERT_TRUE(Q);
      if (Bits == 8)
        for (uint64_t X = 0; X <= Top; ++X)
          ASSERT_EQ(evaluate(*Q, number(int64_t(X))).getSExtValue(),
                    int64_t(X / D));
      const std::optional<Division> Proved =
          prove(*Q, number(0), number(int64_t(Top)), false);
      ASSERT_TRUE(Proved);
      EXPECT_EQ(Proved->Divisor.getSExtValue(), int64_t(D));
      EXPECT_FALSE(Proved->Remainder);
      // x - d * q, as the remainder is computed from the quotient.
      const std::optional<Form> Rest =
          add(leaf(), scale(*Q, number(-int64_t(D))));
      ASSERT_TRUE(Rest);
      const std::optional<Division> Remainder =
          prove(*Rest, number(0), number(int64_t(Top)), false);
      ASSERT_TRUE(Remainder);
      EXPECT_EQ(Remainder->Divisor.getSExtValue(), int64_t(D));
      EXPECT_TRUE(Remainder->Remainder);
    }
  }
}

TEST(MedConstantDivision, EverySignedDivisorOfEightAndSixteenBitsIsProved) {
  for (unsigned Bits : {8u, 16u}) {
    const int64_t Min = -(int64_t(1) << (Bits - 1));
    const int64_t Max = (int64_t(1) << (Bits - 1)) - 1;
    for (int64_t D = Min; D <= Max; ++D) {
      if (D >= -1 && D <= 1)
        continue;
      SCOPED_TRACE(testing::Message() << Bits << " bits, d " << D);
      if (Bits == 8)
        eachDividend(Min, Max, [&](int64_t X) {
          // C leaves the one quotient that overflows undefined.
          if (X != Min || D != -1)
            ASSERT_EQ(signedRecipeValue(Bits, D, X), quotient(X, D)) << X;
        });
      const std::optional<Form> Q = signedRecipe(Bits, D);
      ASSERT_TRUE(Q);
      if (Bits == 8)
        eachDividend(Min, Max, [&](int64_t X) {
          ASSERT_EQ(evaluate(*Q, number(X)).getSExtValue(), quotient(X, D))
              << X;
        });
      const std::optional<Division> Proved =
          prove(*Q, number(Min), number(Max), true);
      ASSERT_TRUE(Proved);
      EXPECT_EQ(Proved->Divisor.getSExtValue(), D);
      EXPECT_FALSE(Proved->Remainder);
      // The remainder of a positive divisor, x - d * q.
      if (D < 0)
        continue;
      const std::optional<Form> Rest = add(leaf(), scale(*Q, number(-D)));
      ASSERT_TRUE(Rest);
      const std::optional<Division> Remainder =
          prove(*Rest, number(Min), number(Max), true);
      ASSERT_TRUE(Remainder);
      EXPECT_EQ(Remainder->Divisor.getSExtValue(), D);
      EXPECT_TRUE(Remainder->Remainder);
    }
  }
}

TEST(MedConstantDivision, ThirtyTwoAndSixtyFourBitDivisorsAreProved) {
  std::mt19937_64 Random(0x5eed);
  for (unsigned Bits : {32u, 64u}) {
    const APInt Top = APInt::getMaxValue(Bits);
    std::vector<uint64_t> Divisors = {
        3,  5,   6,    7,          10,         12,        25,
        60, 641, 1000, 1000000007, 0x7FFFFFFF, 0xFFFFFFFF};
    for (unsigned K = 1; K < Bits; ++K) {
      Divisors.push_back((uint64_t(1) << K) + 1);
      Divisors.push_back((uint64_t(1) << K) - 1);
    }
    for (int I = 0; I < 400; ++I)
      Divisors.push_back(Random() >> (Random() % Bits));
    for (uint64_t D : Divisors) {
      D &= Top.getZExtValue();
      if (D < 2)
        continue;
      SCOPED_TRACE(testing::Message() << Bits << " bits, d " << D);
      const std::optional<Form> Q = unsignedRecipe(Bits, D);
      if (!Q) // LLVM widened the multiplication: no recipe of these.
        continue;
      for (int64_t X : samples(Bits, false, int64_t(D), Random)) {
        const uint64_t Unsigned = uint64_t(X);
        ASSERT_EQ(unsignedRecipeValue(Bits, D, Unsigned), Unsigned / D);
        ASSERT_EQ(evaluate(*Q, wide(APInt(Bits, Unsigned), false)),
                  number(0) + APInt(kBits, Unsigned / D));
      }
      const std::optional<Division> Proved =
          prove(*Q, number(0), wide(Top, false), false);
      ASSERT_TRUE(Proved);
      EXPECT_EQ(Proved->Divisor, APInt(kBits, D));
    }
    const int64_t Min = APInt::getSignedMinValue(Bits).getSExtValue();
    const int64_t Max = APInt::getSignedMaxValue(Bits).getSExtValue();
    for (uint64_t Drawn : Divisors) {
      const int64_t D = APInt(Bits, Drawn).getSExtValue();
      // C cannot negate the most negative divisor's dividends either way.
      if ((D >= -1 && D <= 1) || D == Min)
        continue;
      SCOPED_TRACE(testing::Message() << Bits << " bits, signed d " << D);
      const std::optional<Form> Q = signedRecipe(Bits, D);
      ASSERT_TRUE(Q);
      for (int64_t X : samples(Bits, true, D, Random)) {
        if (X == Min && D == -1)
          continue;
        ASSERT_EQ(signedRecipeValue(Bits, D, X), quotient(X, D)) << X;
        ASSERT_EQ(evaluate(*Q, number(X)).getSExtValue(), quotient(X, D)) << X;
      }
      const std::optional<Division> Proved =
          prove(*Q, number(Min), number(Max), true);
      ASSERT_TRUE(Proved);
      EXPECT_EQ(Proved->Divisor.getSExtValue(), D);
    }
  }
}

TEST(MedConstantDivision, ANearMissIsNoDivision) {
  // A multiplier, shift or addend one away from a divisor's computes
  // something else for some dividend: whatever prove() states, every
  // dividend must bear it out.
  const auto Confirm = [](const Form &F, int64_t Low, int64_t High,
                          bool Signed) {
    const std::optional<Division> Proved =
        prove(F, number(Low), number(High), Signed);
    if (!Proved)
      return;
    const int64_t D = Proved->Divisor.getSExtValue();
    eachDividend(Low, High, [&](int64_t X) {
      const int64_t Want = Proved->Remainder ? remainder(X, D) : quotient(X, D);
      ASSERT_EQ(evaluate(F, number(X)).getSExtValue(), Want)
          << "d " << D << ", x " << X;
    });
  };
  for (bool Signed : {false, true}) {
    const int64_t Low = Signed ? -128 : 0, High = Signed ? 127 : 255;
    for (int64_t D = Signed ? -128 : 2; D <= High; ++D) {
      if (D >= -1 && D <= 1)
        continue;
      SCOPED_TRACE(testing::Message() << (Signed ? "signed " : "") << D);
      const std::optional<Form> Q =
          Signed ? signedRecipe(8, D) : unsignedRecipe(8, uint64_t(D));
      ASSERT_TRUE(Q);
      for (int Delta : {-2, -1, 1, 2}) {
        for (int Field = 0; Field < 10; ++Field) {
          Form Near = *Q;
          const APInt Step = number(Delta);
          if (Field == 0) {
            Near.Slope += Step;
          } else if (Field <= 3) {
            Near.Inner[Field - 1] += Step;
          } else if (Field <= 6) {
            Near.Outer[Field - 4] += Step;
          } else if (Field == 7) {
            for (APInt &Part : Near.Inner)
              Part += Step;
          } else if (Field == 8) {
            for (APInt &Part : Near.Outer)
              Part += Step;
          } else {
            if (int(Near.Shift) + Delta < 0)
              continue;
            Near.Shift = unsigned(int(Near.Shift) + Delta);
          }
          Confirm(Near, Low, High, Signed);
          if (D > 0)
            if (const std::optional<Form> Rest =
                    add(leaf(), scale(Near, number(-D))))
              Confirm(*Rest, Low, High, Signed);
        }
      }
    }
  }
  // Forms of no recipe at all.
  std::mt19937_64 Random(42);
  for (int I = 0; I < 20000; ++I) {
    Form F;
    F.Scale = number(1);
    F.Slope = number(int64_t(Random() % 4096) - 2048);
    for (APInt &Part : F.Inner)
      Part = number(int64_t(Random() % 17) - 8);
    for (APInt &Part : F.Outer)
      Part = number(int64_t(Random() % 5) - 2);
    F.Shift = unsigned(Random() % 14);
    F.Pre = unsigned(Random() % 3);
    const bool Signed = Random() % 2;
    if (Random() % 4 == 0) {
      F.Linear = number(1);
      F.Scale = number(-int64_t(2 + Random() % 20));
    }
    Confirm(F, Signed ? -128 : 0, Signed ? 127 : 255, Signed);
  }
}

TEST(MedConstantDivision, TheAlgebraComputesWhatItsOperationsDo) {
  std::mt19937_64 Random(7);
  const auto Draw = [&]() {
    Form F;
    if (Random() % 3) {
      F.Scale = number(int64_t(Random() % 7) - 3);
      F.Slope = number(int64_t(Random() % 513) - 256);
      for (APInt &Part : F.Inner)
        Part = number(int64_t(Random() % 9) - 4);
      F.Shift = unsigned(Random() % 10);
      F.Pre = unsigned(Random() % 3);
    }
    F.Linear = number(int64_t(Random() % 9) - 4);
    for (APInt &Part : F.Outer)
      Part = number(int64_t(Random() % 33) - 16);
    if (F.Scale.isZero())
      F = add(F, constant(number(0))).value();
    return F;
  };
  for (int I = 0; I < 2000; ++I) {
    const Form A = Draw(), B = Random() % 2 ? Draw() : A;
    const bool Signed = Random() % 2;
    const int64_t Low = Signed ? -128 : 0, High = Signed ? 127 : 255;
    const APInt K = number(int64_t(Random() % 11) - 5);
    const unsigned R = unsigned(Random() % 9);
    const std::optional<Form> Sum = add(A, B);
    const Form Product = scale(A, K);
    const std::optional<Form> Shifted = floorShift(A, R);
    const std::optional<Form> Sign = negative(A, number(Low), number(High));
    const Bounds Range = bounds(A, number(Low), number(High));
    eachDividend(Low, High, [&](int64_t X) {
      const APInt V = evaluate(A, number(X));
      if (Sum)
        ASSERT_EQ(evaluate(*Sum, number(X)), V + evaluate(B, number(X)));
      ASSERT_EQ(evaluate(Product, number(X)), V * K);
      if (Shifted)
        ASSERT_EQ(evaluate(*Shifted, number(X)), V.ashr(R));
      if (Sign)
        ASSERT_EQ(evaluate(*Sign, number(X)), number(V.isNegative() ? 1 : 0));
      ASSERT_TRUE(Range.Low.sle(V) && V.sle(Range.High)) << X;
    });
  }
}

namespace {

using neverd::MedBlock;
using neverd::MedFunc;
using neverd::MedOp;
using neverd::MedVar;
using neverd::NdOp;

/// A register of x86-64 at an SSA version, as LowToMed names one.
MedVar reg(int Id, int Version, uint16_t Size, uint64_t Offset) {
  MedVar V;
  V.Kind = MedVar::Reg;
  V.TheArch = neverd::Arch::X64;
  V.Id = Id;
  V.SSAVer = Version;
  V.Size = Size;
  V.RegOff = Offset;
  return V;
}

MedVar temp(int Id, uint16_t Size) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.TheArch = neverd::Arch::X64;
  V.Id = Id;
  V.SSAVer = 1;
  V.Size = Size;
  return V;
}

MedVar number(uint64_t Value, uint16_t Size) {
  return MedVar::makeConst(Value, Size);
}

/// One block of operations, `Out = Op In...`, after the entry live-in copy
/// of the dividend's register into itself that LowToMed starts with.
struct Builder {
  MedFunc Func;
  explicit Builder(const MedVar &Entry) {
    Func.Blocks.resize(1);
    Func.Blocks[0].Id = 0;
    op(NdOp::COPY, Entry, {Entry});
  }
  void op(NdOp Opcode, const MedVar &Out, std::initializer_list<MedVar> In) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Output = Out;
    for (const MedVar &V : In)
      Op.addInput(V);
    Func.Blocks[0].Ops.push_back(Op);
  }
  /// The operation defining \p Out.
  const MedOp &def(const MedVar &Out) const {
    for (const MedOp &Op : Func.Blocks[0].Ops)
      if (Op.Output == Out && !(Op.NumInputs && Op.Inputs[0] == Out))
        return Op;
    ADD_FAILURE() << "no definition";
    return Func.Blocks[0].Ops.front();
  }
};

void expectDivision(const MedOp &Op, NdOp Opcode, const MedVar &Dividend,
                    uint64_t Divisor) {
  EXPECT_EQ(Op.Opcode, Opcode);
  ASSERT_EQ(Op.NumInputs, 2u);
  EXPECT_EQ(Op.Inputs[0], Dividend);
  EXPECT_TRUE(Op.Inputs[1].isConst());
  EXPECT_EQ(Op.Inputs[1].ConstVal, Divisor);
  EXPECT_EQ(Op.Inputs[1].Size, Op.Output.Size);
}

const uint64_t Rax = neverd::x86reg::RAX, Rcx = neverd::x86reg::RCX,
               Rdx = neverd::x86reg::RDX, Rdi = neverd::x86reg::RDI;

} // namespace

TEST(MedConstantDivision, AProductsHighBitsByAMultiplierBecomeTheDivision) {
  // mov eax, edi; imul rax, rax, 0x10624dd3; shr rax, 38: an unsigned 32-bit
  // x / 1000 in a 64-bit product, divided at the dividend's width.
  const MedVar Edi = reg(7, 0, 4, Rdi), Rax1 = reg(0, 1, 8, Rax),
               Rax2 = reg(0, 2, 8, Rax), Rax3 = reg(0, 3, 8, Rax);
  Builder B(Edi);
  B.op(NdOp::INT_ZEXT, Rax1, {Edi});
  B.op(NdOp::INT_MULT, Rax2, {Rax1, number(0x10624DD3, 8)});
  B.op(NdOp::INT_RIGHT, Rax3, {Rax2, number(38, 8)});
  EXPECT_TRUE(neverd::recoverConstantDivisions(B.Func));
  // The 64-bit result is the 32-bit quotient widened.
  const MedOp &Root = B.def(Rax3);
  EXPECT_EQ(Root.Opcode, NdOp::INT_ZEXT);
  ASSERT_EQ(Root.NumInputs, 1u);
  expectDivision(B.def(Root.Inputs[0]), NdOp::INT_DIV, Edi, 1000);
}

TEST(MedConstantDivision, ASignedHighHalfReadThroughALogicalShiftDivides) {
  // movsxd rax, edi; imul rax, rax, -0x6db6db6d; shr rax, 32; add eax, edi;
  // the add's 32-bit result widened and read back; sar eax, 2 plus the
  // sign bit of the sum: x / 7, where the logical shift and the narrower
  // read take the signed product's high half.
  const MedVar Edi = reg(7, 0, 4, Rdi), T0 = temp(1, 8),
               Rcx1 = reg(1, 1, 8, Rcx), Rcx2 = reg(1, 2, 8, Rcx),
               Ecx1 = reg(11, 1, 4, Rcx), Eax1 = reg(10, 1, 4, Rax),
               Rax4 = reg(0, 4, 8, Rax), Eax2 = reg(10, 2, 4, Rax),
               Eax3 = reg(10, 3, 4, Rax), Ecx2 = reg(11, 2, 4, Rcx),
               Eax4 = reg(10, 4, 4, Rax);
  Builder B(Edi);
  B.op(NdOp::INT_SEXT, T0, {Edi});
  B.op(NdOp::INT_MULT, Rcx1, {T0, number(0xFFFFFFFF92492493, 8)});
  B.op(NdOp::INT_RIGHT, Rcx2, {Rcx1, number(32, 8)});
  B.op(NdOp::SUBBYTES, Ecx1, {Rcx2, number(0, 8)});
  B.op(NdOp::INT_ADD, Eax1, {Edi, Ecx1});
  B.op(NdOp::INT_ZEXT, Rax4, {Eax1});
  B.op(NdOp::SUBBYTES, Eax2, {Rax4, number(0, 8)});
  B.op(NdOp::INT_ASHR, Eax3, {Eax2, number(2, 4)});
  B.op(NdOp::INT_RIGHT, Ecx2, {Eax2, number(31, 4)});
  B.op(NdOp::INT_ADD, Eax4, {Eax3, Ecx2});
  EXPECT_TRUE(neverd::recoverConstantDivisions(B.Func));
  expectDivision(B.def(Eax4), NdOp::INT_SDIV, Edi, 7);
}

TEST(MedConstantDivision, XLessTenTimesItsQuotientIsTheRemainder) {
  // q = x * 0xcccccccd >> 35, then x - (2q + 8q) as lea computes it.
  const MedVar Edi = reg(7, 0, 4, Rdi), Rcx1 = reg(1, 1, 8, Rcx),
               Rdx1 = reg(2, 1, 8, Rdx), Rdx2 = reg(2, 2, 8, Rdx),
               Edx1 = reg(12, 1, 4, Rdx), Edx2 = reg(12, 2, 4, Rdx),
               Rdx3 = reg(2, 3, 8, Rdx), T1 = temp(1, 8), T2 = temp(2, 8),
               T3 = temp(3, 4), Eax1 = reg(10, 1, 4, Rax);
  Builder B(Edi);
  B.op(NdOp::INT_ZEXT, Rcx1, {Edi});
  B.op(NdOp::INT_MULT, Rdx1, {number(0xCCCCCCCD, 8), Rcx1});
  B.op(NdOp::INT_RIGHT, Rdx2, {Rdx1, number(35, 8)});
  B.op(NdOp::SUBBYTES, Edx1, {Rdx2, number(0, 8)});
  B.op(NdOp::INT_ADD, Edx2, {Edx1, Edx1});
  B.op(NdOp::INT_ZEXT, Rdx3, {Edx2});
  B.op(NdOp::INT_MULT, T1, {Rdx3, number(4, 8)});
  B.op(NdOp::INT_ADD, T2, {Rdx3, T1});
  B.op(NdOp::SUBBYTES, T3, {T2, number(0, 8)});
  B.op(NdOp::INT_SUB, Eax1, {Edi, T3});
  // A function LowToMed kept without SSA names a register's versions
  // without one definition each: it stays as it is.
  MedFunc Unversioned = B.Func;
  Unversioned.SkippedSSA = true;
  EXPECT_FALSE(neverd::recoverConstantDivisions(Unversioned));
  EXPECT_TRUE(neverd::recoverConstantDivisions(B.Func));
  expectDivision(B.def(Eax1), NdOp::INT_REM, Edi, 10);
  expectDivision(B.def(Edx1), NdOp::INT_DIV, Edi, 10);
}

TEST(MedConstantDivision, ASignedRoundingSelectDividesByAPowerOfTwo) {
  // lea eax, [rdi + 7]; test edi, edi; cmovns eax, edi; sar eax, 3: the
  // addend reads the 64-bit register, whose low half is the dividend.
  const MedVar Edi = reg(7, 0, 4, Rdi), RdiEntry = reg(57, 0, 8, Rdi),
               T0 = temp(1, 8), T2 = temp(2, 4), T5 = temp(5, 4),
               Sf = temp(6, 1), T15 = temp(7, 1), Eax1 = reg(10, 1, 4, Rax),
               Eax2 = reg(10, 2, 4, Rax);
  Builder B(Edi);
  B.op(NdOp::INT_ADD, T0, {RdiEntry, number(7, 8)});
  B.op(NdOp::SUBBYTES, T2, {T0, number(0, 8)});
  B.op(NdOp::INT_AND, T5, {Edi, Edi});
  B.op(NdOp::INT_SLESS, Sf, {T5, number(0, 4)});
  B.op(NdOp::BOOL_NOT, T15, {Sf});
  B.op(NdOp::SELECT, Eax1, {T15, Edi, T2});
  B.op(NdOp::INT_ASHR, Eax2, {Eax1, number(3, 4)});
  EXPECT_TRUE(neverd::recoverConstantDivisions(B.Func));
  expectDivision(B.def(Eax2), NdOp::INT_SDIV, Edi, 8);
}

TEST(MedConstantDivision, ARegistersLowHalfDividesWhereNothingElseIsRead) {
  // RISC-V's unsigned 32-bit x / 1000: slli a1, a0, 32; mulhu a0, a1, M << 32;
  // srli a0, a0, 38.  The shift leaves only a0's low half in the product, so
  // that half is the dividend, which a view the pass makes holds.
  const MedVar A0 = reg(10, 0, 8, Rdi), T1 = temp(1, 8), T2 = temp(2, 16),
               T3 = temp(3, 16), T4 = temp(4, 16), T5 = temp(5, 8),
               Result = reg(10, 1, 8, Rdi);
  {
    Builder B(A0);
    B.op(NdOp::INT_LEFT, T1, {A0, number(32, 8)});
    B.op(NdOp::INT_ZEXT, T2, {T1});
    B.op(NdOp::INT_ZEXT, T3, {number(0x10624DD300000000ull, 8)});
    B.op(NdOp::INT_MULT, T4, {T2, T3});
    B.op(NdOp::SUBBYTES, T5, {T4, number(8, 4)});
    B.op(NdOp::INT_RIGHT, Result, {T5, number(38, 8)});
    EXPECT_TRUE(neverd::recoverConstantDivisions(B.Func));
    const MedOp &Root = B.def(Result);
    EXPECT_EQ(Root.Opcode, NdOp::INT_ZEXT);
    ASSERT_EQ(Root.NumInputs, 1u);
    const MedOp &Quotient = B.def(Root.Inputs[0]);
    ASSERT_EQ(Quotient.Opcode, NdOp::INT_DIV);
    ASSERT_EQ(Quotient.NumInputs, 2u);
    EXPECT_EQ(Quotient.Inputs[1].ConstVal, 1000u);
    EXPECT_EQ(Quotient.Inputs[1].Size, 4u);
    const MedOp &View = B.def(Quotient.Inputs[0]);
    EXPECT_EQ(View.Opcode, NdOp::SUBBYTES);
    ASSERT_EQ(View.NumInputs, 2u);
    EXPECT_EQ(View.Inputs[0], A0);
    EXPECT_EQ(View.Output.Size, 4u);
  }
  // A product of the whole register reads its upper half too, which no
  // narrower dividend states: it stays as it is.
  {
    Builder B(A0);
    B.op(NdOp::INT_MULT, T1, {A0, number(0x10624DD3, 8)});
    B.op(NdOp::INT_RIGHT, Result, {T1, number(38, 8)});
    EXPECT_FALSE(neverd::recoverConstantDivisions(B.Func));
    EXPECT_EQ(B.def(Result).Opcode, NdOp::INT_RIGHT);
  }
}

TEST(MedConstantDivision, AProductThatCanWrapOrAMultiplierOffByOneStays) {
  // imul eax, edi, 0xcccd; shr eax, 18 is x / 5 only for x below 2^16,
  // which nothing in it states: 0x50000 gives 1.
  {
    const MedVar Edi = reg(7, 0, 4, Rdi), Eax1 = reg(10, 1, 4, Rax),
                 Eax2 = reg(10, 2, 4, Rax);
    Builder B(Edi);
    B.op(NdOp::INT_MULT, Eax1, {Edi, number(0xCCCD, 4)});
    B.op(NdOp::INT_RIGHT, Eax2, {Eax1, number(18, 4)});
    EXPECT_FALSE(neverd::recoverConstantDivisions(B.Func));
    EXPECT_EQ(B.def(Eax2).Opcode, NdOp::INT_RIGHT);
  }
  // One more than 1000's multiplier gives 4294967 for 0xfffffed7.
  {
    const MedVar Edi = reg(7, 0, 4, Rdi), Rax1 = reg(0, 1, 8, Rax),
                 Rax2 = reg(0, 2, 8, Rax), Rax3 = reg(0, 3, 8, Rax);
    Builder B(Edi);
    B.op(NdOp::INT_ZEXT, Rax1, {Edi});
    B.op(NdOp::INT_MULT, Rax2, {Rax1, number(0x10624DD4, 8)});
    B.op(NdOp::INT_RIGHT, Rax3, {Rax2, number(38, 8)});
    EXPECT_FALSE(neverd::recoverConstantDivisions(B.Func));
    EXPECT_EQ(B.def(Rax3).Opcode, NdOp::INT_RIGHT);
  }
}
