//===- SymExprEval.cpp - Evaluating symbolic expressions -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements one-shot expression evaluation, the reusable \c SymEvalPlan,
/// and the width-exact operator semantics shared with MBA verification.
///
//===----------------------------------------------------------------------===//

#include "../SymFunnel.h"
#include "../SymWordProduct.h"

#include "neverd/symbolic/Limits.h"
#include "neverd/symbolic/SymExpr.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <limits>
#include <tuple>
#include <utility>

namespace neverd::symbolic {

namespace {

bool preservesLowBits(SymOp Op) {
  return Op == SymOp::Add || Op == SymOp::Mul || Op == SymOp::And ||
         Op == SymOp::Or || Op == SymOp::Xor || Op == SymOp::Not;
}

unsigned literalSuffixZeros(const SymContext &Ctx, SymRef R) {
  const auto Words = Ctx.constWords(R);
  return std::min(Ctx.width(R), llvm::APInt::tcLSB(Words.data(), Words.size()));
}

// A concatenated literal tail or the common scale of both addends supplies
// a proven zero suffix. The coefficient itself still needs its complete value.
unsigned factorScaleZeros(const SymContext &Ctx, SymRef S) {
  if (Ctx.op(S) == SymOp::Concat) {
    const auto Tail = Ctx.operands(S).back();
    if (!Ctx.isConst(Tail))
      return 0;
    return literalSuffixZeros(Ctx, Tail);
  }
  if (Ctx.op(S) != SymOp::Add || Ctx.numOperands(S) != 2)
    return 0;
  unsigned Zeros = Ctx.width(S);
  for (SymRef T : Ctx.operands(S)) {
    if (Ctx.op(T) == SymOp::Mul)
      T = Ctx.operand(T, 0);
    if (!Ctx.isConst(T))
      return 0;
    Zeros = std::min(Zeros, literalSuffixZeros(Ctx, T));
    if (!Zeros)
      break;
  }
  return Zeros;
}

// Outside the modular prefix algebra, retain the complete input unless
// a static extraction in the low limb establishes a smaller prefix.
template <bool Wide = false, typename Step, typename Visitor>
llvm::SmallVector<unsigned, 64>
visitRequiredPrefixes(const SymContext &Ctx, SymRef Root, uint32_t RootSlot,
                      size_t NumSlots, llvm::MutableArrayRef<Step> Steps,
                      llvm::ArrayRef<uint32_t> Args, Visitor Visit) {
  llvm::SmallVector<unsigned, 64> Needed(NumSlots, 1);
  Needed[RootSlot] = Ctx.width(Root);
  for (auto &St : llvm::reverse(Steps)) {
    const auto Demand = Needed[St.OutputSlot];
    const auto Operands = Ctx.operands(St.Node);
    unsigned Zeros = 0;
    if (St.Op == SymOp::Mul && Ctx.isConst(Operands.front()))
      Zeros = literalSuffixZeros(Ctx, Operands.front());
    unsigned Coefficient = 0;
    if constexpr (Wide) {
      if (St.Op == SymOp::Mul && Demand > 64 && Zeros < Demand - 64) {
        for (unsigned I = 0; I < Operands.size(); ++I) {
          const unsigned Candidate = factorScaleZeros(Ctx, Operands[I]);
          if (Candidate > Zeros &&
              (Candidate >= Demand - 64 ||
               llvm::APInt::getNumWords(Demand - Candidate) <
                   llvm::APInt::getNumWords(Demand - Zeros))) {
            Zeros = Candidate;
            Coefficient = I;
            if (Candidate >= Demand - 64)
              break;
          }
        }
      }
    }
    for (size_t I = 0; I < Operands.size(); ++I) {
      unsigned Bits = Ctx.width(Operands[I]);
      if (preservesLowBits(St.Op)) {
        Bits = Demand;
        if (Zeros && I != Coefficient)
          Bits -= std::min(Bits - 1, Zeros);
      }
      // An inline extraction reads at most this many low source bits.
      // Keep the offset: a carry into the first selected bit is observable.
      // The maximum below also covers consumers of the full source word.
      if (Wide && St.Op == SymOp::Extract && St.Width <= 64 &&
          St.Aux <= 64 - St.Width)
        Bits = unsigned(St.Aux) + St.Width;
      auto &Required = Needed[Args[St.FirstArg + I]];
      Required = std::max(Required, Bits);
    }
    Visit(St, Demand, Zeros, Coefficient);
  }
  return Needed;
}

// A scaled product can discard constant offsets in its factors. Account for
// every use before replacing a neutral residue by its operand slot. Retain
// all variable steps and scratch slots: callbacks and the public work count
// still describe the original reachable DAG.
template <typename Step>
LLVM_ATTRIBUTE_NOINLINE size_t prepareNativeResidues(
    const SymContext &Ctx, SymRef Root, uint32_t &RootSlot, size_t NumSlots,
    llvm::MutableArrayRef<Step> Steps, llvm::MutableArrayRef<uint32_t> Args) {
  unsigned ProductBits = 0;
  const auto Needed = visitRequiredPrefixes(
      Ctx, Root, RootSlot, NumSlots, Steps, Args,
      [&](const Step &St, unsigned Demand, unsigned Zeros, unsigned) {
        if (!Zeros || Zeros >= Demand)
          return;
        const unsigned Bits = Demand - Zeros;
        // More factors than distinct residues makes repeated prefixes likely.
        // NumArgs is 32 bits, so no modulus of 2^32 or larger can qualify.
        if (Bits < 32 && St.NumArgs - 1 > (uint32_t(1) << Bits))
          ProductBits = std::max(ProductBits, Bits);
      });
  using ResidueKey = std::tuple<unsigned, unsigned, uint32_t, uint32_t>;
  llvm::DenseMap<ResidueKey, uint32_t> Residues;
  llvm::SmallVector<uint32_t, 64> Aliases;
  Aliases.reserve(NumSlots);
  for (size_t I = 0; I < NumSlots; ++I)
    Aliases.push_back(I);
  size_t Out = 0;
  for (const auto &St : Steps) {
    for (size_t I = 0; I < St.NumArgs; ++I)
      Args[St.FirstArg + I] = Aliases[Args[St.FirstArg + I]];
    if (St.NumArgs == 2 &&
        (St.Op == SymOp::Add || St.Op == SymOp::Mul || St.Op == SymOp::And ||
         St.Op == SymOp::Or || St.Op == SymOp::Xor) &&
        Ctx.isConst(Ctx.operand(St.Node, 0))) {
      const auto Mask = ~uint64_t(0) >> (64 - Needed[St.OutputSlot]);
      const auto Low = Ctx.node(Ctx.operand(St.Node, 0)).Aux & Mask;
      const bool Neutral = St.Op == SymOp::Mul   ? Low == 1
                           : St.Op == SymOp::And ? Low == Mask
                                                 : Low == 0;
      if (Neutral) {
        Aliases[St.OutputSlot] = Args[St.FirstArg + 1];
        continue;
      }
    }
    // Each consumer observes at most Needed[slot] bits. Two binary words
    // with identical projected inputs and operation can share that slot,
    // even when different constants made them distinct full-width nodes.
    unsigned Bits = Needed[St.OutputSlot];
    if (Bits <= ProductBits && St.NumArgs == 2 && preservesLowBits(St.Op)) {
      const auto First = Ctx.operand(St.Node, 0);
      const bool Constant = Ctx.isConst(First);
      uint32_t L = Args[St.FirstArg], R = Args[St.FirstArg + 1];
      if (Constant)
        L = Ctx.node(First).Aux & ((uint32_t(1) << Bits) - 1);
      else if (L > R)
        std::swap(L, R);
      auto [It, Inserted] = Residues.try_emplace(
          ResidueKey{2 * unsigned(St.Op) + Constant, Bits, L, R},
          St.OutputSlot);
      if (!Inserted) {
        Aliases[St.OutputSlot] = It->second;
        continue;
      }
    }
    Steps[Out++] = St;
  }
  RootSlot = Aliases[RootSlot];
  return Out;
}

// A clipped product may leave a wide correction K = L - (L << D).
// Derive D from the first differing bit, then check the entire literal.
// There may be a borrow across many zero limbs.
unsigned correctionDistance(const SymContext &Ctx, SymRef Literal) {
  const uint64_t Low = Ctx.constWords(Literal).front();
  if (!Low)
    return 0;
  const auto K = Ctx.constValue(Literal);
  if (K.isSignedIntN(64))
    return 0;
  // K and Unit agree through bit 63, and Low is nonzero.
  // Their nonzero difference has strictly more trailing zeros.
  const llvm::APInt Unit(K.getBitWidth(), Low, true);
  const unsigned D = (K - Unit).countr_zero() - std::countr_zero(Low);
  return K == Unit - Unit.shl(D) ? D : 0;
}

// Run only for wide plans, after lowering has resolved every operand slot.
// Keeping this pass out of the constructor also keeps its scratch storage and
// register saves out of native plans. Step is SymEvalPlan's private step type.
template <typename Step>
LLVM_ATTRIBUTE_NOINLINE bool
prepareWidePrefixes(const SymContext &Ctx, SymRef Root, uint32_t RootSlot,
                    size_t NumSlots, llvm::MutableArrayRef<Step> Steps,
                    llvm::MutableArrayRef<uint32_t> ArgSlots) {
  bool Weighted = false;
  const bool ScaledProduct = Ctx.op(Root) == SymOp::Mul &&
                             Ctx.numOperands(Root) > 2 &&
                             Ctx.isConst(Ctx.operand(Root, 0));
  visitRequiredPrefixes<true>(
      Ctx, Root, RootSlot, NumSlots, Steps, ArgSlots,
      [&](Step &St, unsigned Demand, unsigned Zeros, unsigned Coefficient) {
        if (Demand <= 64 && Demand < St.Width) {
          // The low lane can come directly from a carrier, or from the
          // unwrapped input suffix of a constant right shift or rotation.
          unsigned Start = 0;
          bool Extract = false;
          switch (St.Op) {
          case SymOp::ZExt:
          case SymOp::SExt:
          case SymOp::Concat:
            if (Demand <= Ctx.width(Ctx.operands(St.Node).back())) {
              St.FirstArg += St.NumArgs - 1;
              Extract = true;
            }
            break;
          case SymOp::LShr:
          case SymOp::AShr:
          case SymOp::Rol:
          case SymOp::Ror:
            Start = detail::sourceSuffixStart(Ctx, St.Node);
            Extract = Start && Start <= St.Width - Demand;
            break;
          default:
            break;
          }
          if (Extract) {
            St.NumArgs = 1;
            St.Op = SymOp::Extract;
            St.Aux = Start;
            St.Width = Demand;
            return;
          }
        }
        if (ScaledProduct && St.Op == SymOp::Add && Demand < St.Width &&
            Ctx.op(Ctx.operand(St.Node, 0)) == SymOp::Mul) {
          St.Aux = Demand;
          Weighted = true;
        }
        if (preservesLowBits(St.Op) && Demand <= 64)
          St.Width = Demand;
        // A nonnative prefix can still be much shorter than its carrier.
        // The maximum demand already accounts for every use of this value.
        if (Demand > 64 && !St.Aux &&
            (St.Op == SymOp::Add || St.Op == SymOp::SExt ||
             St.Op == SymOp::ZExt) &&
            llvm::APInt::getNumWords(Demand) <
                llvm::APInt::getNumWords(St.Width))
          St.Width = Demand;
        if (Zeros && Demand > 64) {
          const unsigned FactorBits = Demand - std::min(Demand - 1, Zeros);
          // A flat product amortizes narrowing across its operands. For two
          // factors, keep the cheap scalar-literal multiply and project a
          // dynamic coefficient only when at least half the limbs disappear.
          const size_t PrefixWords = llvm::APInt::getNumWords(FactorBits);
          const size_t FullWords = llvm::APInt::getNumWords(St.Width);
          if (FactorBits <= 64 ||
              (St.NumArgs > 2
                   ? PrefixWords < FullWords
                   : !Ctx.isConst(Ctx.operand(St.Node, Coefficient)) &&
                         PrefixWords <= FullWords / 2)) {
            St.Aux = FactorBits;
            // A native residue needs only this slice of the full coefficient.
            if (FactorBits <= 64)
              St.Width = Demand;
            std::swap(ArgSlots[St.FirstArg],
                      ArgSlots[St.FirstArg + Coefficient]);
          }
        }
        if (St.Op == SymOp::Mul && St.NumArgs == 2 && !St.Aux && Demand > 64) {
          // Even a one-limb scale visits the full result once. A product of
          // two observed prefixes takes at most N*N limb products.
          const size_t N = llvm::APInt::getNumWords(Demand);
          if (N <= llvm::APInt::getNumWords(St.Width) / N)
            St.Width = Demand;
          else if (Demand == St.Width &&
                   N >= 2 * ::neverd::limits::symbolic::
                                kSymExprMinProductLimbReduction &&
                   Ctx.isConst(Ctx.operand(St.Node, 0))) {
            // Low 32 bits denote a prefix width; a nonzero upper half
            // instead records a verified correction distance.
            St.Aux = uint64_t(correctionDistance(Ctx, Ctx.operand(St.Node, 0)))
                     << 32;
          }
        }
      });
  return Weighted;
}

// If any four weights on the same evaluation slot multiply to zero modulo
// 2^Bits, their affine product has degree at most three in that slot. Build
// the coefficients once and evaluate the original input at every assignment.
size_t groupAffineFactors(llvm::MutableArrayRef<uint32_t> Slots,
                          llvm::SmallVectorImpl<uint64_t> &Words,
                          llvm::MutableArrayRef<uint8_t> Uses, unsigned Bits) {
  const unsigned N = llvm::APInt::getNumWords(Bits);
  const size_t Stride = 1 + 2 * size_t(N);
  const unsigned MinZeros = llvm::divideCeil(Bits, 4u);
  auto Eligible = [&](size_t I) {
    const auto *Row = Words.data() + I * Stride;
    return Row[0] == 1 && llvm::APInt::tcLSB(Row + 1 + N, N) >= MinZeros;
  };
  llvm::fill(Uses, 0);
  bool CanGroup = false;
  for (auto [I, Slot] : llvm::enumerate(Slots.drop_front()))
    if (Uses[Slot] < 3 && Eligible(I))
      CanGroup |= ++Uses[Slot] == 3;
  if (!CanGroup)
    return Slots.size();

  struct Polynomial {
    uint32_t Slot;
    unsigned MinZeros;
  };
  llvm::DenseMap<uint32_t, unsigned> Index;
  llvm::SmallVector<Polynomial, 4> Groups;
  llvm::SmallVector<uint64_t, 32> Coefficients;
  llvm::SmallVector<uint64_t, 8> Scratch(2 * size_t(N));
  size_t Kept = 0;
  for (auto [I, Slot] : llvm::enumerate(Slots.drop_front())) {
    const auto Row = llvm::ArrayRef(Words).slice(I * Stride, Stride);
    if (Uses[Slot] < 3 || !Eligible(I)) {
      if (Kept != I) {
        Slots[Kept + 1] = Slot;
        llvm::copy(Row, Words.begin() + Kept * Stride);
      }
      ++Kept;
      continue;
    }
    const auto *A = Row.data() + 1;
    const auto *B = A + N;
    const unsigned Zeros = std::min(Bits, llvm::APInt::tcLSB(B, N));
    const auto [It, New] = Index.try_emplace(Slot, Groups.size());
    if (New) {
      Groups.push_back({Slot, Zeros});
      Coefficients.append(A, B + N);
      Coefficients.append(2 * size_t(N), 0);
      continue;
    }
    auto &G = Groups[It->second];
    G.MinZeros = std::min(G.MinZeros, Zeros);
    auto *C = Coefficients.data() + It->second * 4 * size_t(N);
    // Every coefficient of degree d carries at least d * MinZeros zero
    // bits. Accumulate descending degrees so the previous row stays live.
    const unsigned Degree = (Bits - 1) / G.MinZeros;
    if (N == 1) {
      for (unsigned K = Degree; K; --K)
        C[K] = C[K] * *A + C[K - 1] * *B;
      C[0] *= *A;
    } else {
      auto *First = Scratch.data(), *Second = First + N;
      for (unsigned K = Degree; K; --K) {
        auto *Current = C + K * N;
        llvm::APInt::tcMultiply(First, Current, A, N);
        llvm::APInt::tcMultiply(Second, Current - N, B, N);
        llvm::APInt::tcAdd(First, Second, 0, N);
        std::copy_n(First, N, Current);
      }
      llvm::APInt::tcMultiply(First, C, A, N);
      std::copy_n(First, N, C);
    }
  }
  Words.resize(Kept * Stride);
  const uint64_t LastMask = ~uint64_t(0) >> ((-Bits) % 64);
  for (const auto &[I, G] : llvm::enumerate(Groups)) {
    Slots[++Kept] = G.Slot;
    auto *C = Coefficients.data() + 4 * I * N;
    unsigned Degree = std::max(1u, (Bits - 1) / G.MinZeros);
    for (unsigned K = 0; K <= Degree; ++K)
      C[(K + 1) * N - 1] &= LastMask;
    while (Degree > 1 && llvm::all_of(llvm::ArrayRef(C + Degree * N, N),
                                      [](uint64_t Word) { return !Word; }))
      --Degree;
    Words.push_back(Degree == 1);
    if (Degree > 1)
      Words.push_back(Degree);
    Words.append(C, C + (Degree + 1) * N);
  }
  return Kept + 1;
}

// Prune the newly bypassed arithmetic, preserving variable lookup order and
// all slots reachable from other consumers. A lowered row starts with its
// source slots; coefficient words stored after those slots are immediates.
template <typename Step>
size_t retainLiveWideSteps(
    llvm::MutableArrayRef<Step> Steps, llvm::ArrayRef<uint32_t> Args,
    llvm::MutableArrayRef<uint8_t> Needed,
    llvm::SmallVectorImpl<std::pair<uint32_t, SymRef>> &Constants) {
  llvm::fill(Needed, 0);
  Needed[Steps.back().OutputSlot] = 1;
  for (const auto &St : llvm::reverse(Steps))
    if (Needed[St.OutputSlot])
      for (auto Slot : Args.slice(St.FirstArg, St.NumArgs))
        Needed[Slot] = 1;
  llvm::erase_if(Constants, [&](const auto &C) { return !Needed[C.first]; });
  size_t Count = 0;
  for (const auto &St : Steps)
    if (St.Op == SymOp::Var || Needed[St.OutputSlot])
      Steps[Count++] = St;
  return Count;
}

// In C * product(A + B*x) only the low W-ctz(C) bits of each factor
// can reach the result. Lower each literal affine chain once in that ring.
// Each surviving source is still evaluated independently at every assignment.
template <typename Step, typename SlotMap>
size_t prepareAffineFactors(
    const SymContext &Ctx, SymRef Root, llvm::MutableArrayRef<Step> Steps,
    llvm::MutableArrayRef<uint32_t> Args, const SlotMap &Slot,
    llvm::SmallVectorImpl<uint64_t> &Words,
    llvm::SmallVectorImpl<std::pair<uint32_t, SymRef>> &Constants) {
  const auto Factors = Ctx.operands(Root);
  const auto Width = Ctx.width(Root);
  if (Factors.size() < 3 || !Ctx.isConst(Factors.front()) ||
      Ctx.op(Factors[1]) != SymOp::Add)
    return Steps.size();
  const unsigned Bits = Width - Ctx.constValue(Factors.front()).countr_zero();
  if (Bits == Width)
    return Steps.size();

  // The ordinary DAG already shares identical factors. Allocate one row
  // per distinct affine factor and retain its multiplicity in the product.
  size_t Unique = 0;
  SymRef Previous;
  for (auto F : Factors.drop_front()) {
    if (F == Previous)
      continue;
    if (Ctx.op(F) != SymOp::Add || Ctx.numOperands(F) != 2 ||
        !Ctx.isConst(Ctx.operand(F, 0)))
      return Steps.size();
    Previous = F;
    ++Unique;
  }
  // Stop peeling at a shared coordinate: its original slot computes it
  // once even when long affine chains feed many different factors.
  llvm::SmallVector<uint8_t, 64> Uses(Slot.size());
  for (const auto I : Args)
    Uses[I] = std::min<unsigned>(2, Uses[I] + 1);
  const auto N = llvm::APInt::getNumWords(Bits);
  auto Slots = Args.slice(Steps.back().FirstArg, Unique + 1);
  Slots.front() = Slot.find(Factors.front().index())->second - 1;
  Words.reserve((1 + 2 * size_t(N)) * Unique);
  struct Slice {
    unsigned Bits;
    uint32_t Slot;
  };
  llvm::DenseMap<std::pair<uint32_t, unsigned>, unsigned> SliceIndex;
  llvm::SmallVector<Slice, 8> Slices;
  llvm::SmallVector<std::pair<size_t, unsigned>, 16> SliceRows;
  size_t Out = 1;
  auto AppendSource = [&](SymRef F, unsigned Live) {
    const auto SourceSlot = Slot.find(F.index())->second - 1;
    // A row guarantees its requested bits, even when the evaluation plan
    // already narrowed the motion. Keep the largest such request at a start.
    const bool Extract = Ctx.op(F) == SymOp::Extract;
    const unsigned Start =
        Extract ? Ctx.node(F).Aux : detail::sourceSuffixStart(Ctx, F);
    if (Extract || Start) {
      const auto Source = Ctx.operand(F, 0);
      const unsigned Available =
          Extract ? Ctx.width(F) : Ctx.width(Source) - Start;
      if (Live <= Available) {
        const auto [It, New] =
            SliceIndex.try_emplace({Source.index(), Start}, Slices.size());
        const auto Index = It->second;
        if (New)
          Slices.push_back({Live, SourceSlot});
        else if (Live > Slices[Index].Bits)
          Slices[Index] = {Live, SourceSlot};
        SliceRows.emplace_back(Out, Index);
      }
    }
    Slots[Out++] = SourceSlot;
  };
  for (size_t I = 1; I < Factors.size();) {
    auto F = Factors[I];
    const auto First = I++;
    while (I < Factors.size() && Factors[I] == F)
      ++I;
    size_t Copies = I - First;
    const auto Scaled = Ctx.operand(F, 1);
    if (Copies == 1 && Ctx.op(Scaled) == SymOp::Mul &&
        Ctx.numOperands(Scaled) == 2 && Ctx.isConst(Ctx.operand(Scaled, 0))) {
      const auto Weight = Ctx.constWords(Ctx.operand(Scaled, 0)).take_front(N);
      const unsigned Live =
          Bits - std::min(Bits, llvm::APInt::tcLSB(Weight.data(), N));
      auto Source = Ctx.operand(Scaled, 1);
      const auto Op = Ctx.op(Source);
      if (Op == SymOp::Concat || Op == SymOp::SExt || Op == SymOp::ZExt) {
        const auto Low = Ctx.operands(Source).back();
        if (Ctx.width(Low) >= Live)
          Source = Low;
      }
      // The remaining source is a real slice, shift or input. Its original
      // slot supplies every bit retained by the literal weight.
      const auto SourceOp = Ctx.op(Source);
      if (SourceOp == SymOp::Extract || SourceOp == SymOp::LShr ||
          SourceOp == SymOp::AShr || SourceOp == SymOp::Rol ||
          SourceOp == SymOp::Ror || SourceOp == SymOp::Var) {
        const auto Offset = Ctx.constWords(Ctx.operand(F, 0)).take_front(N);
        Words.push_back(1);
        Words.append(Offset.begin(), Offset.end());
        Words.append(Weight.begin(), Weight.end());
        AppendSource(Source, Live);
        continue;
      }
    }
    llvm::APInt A(Bits, Ctx.constWords(Ctx.operand(F, 0)).take_front(N));
    F = Ctx.operand(F, 1);
    llvm::APInt B(Bits, 1);
    while (Uses[Slot.find(F.index())->second - 1] == 1) {
      const auto Op = Ctx.op(F);
      const auto Children = Ctx.operands(F);
      if ((Op == SymOp::Add || Op == SymOp::Mul) && Children.size() == 2 &&
          Ctx.isConst(Children.front())) {
        llvm::APInt K(Bits, Ctx.constWords(Children.front()).take_front(N));
        if (Op == SymOp::Mul)
          B = B.isOne() ? std::move(K) : B * K;
        else
          A += B * K;
        F = Children.back();
        continue;
      }
      if ((Op == SymOp::Concat || Op == SymOp::ZExt || Op == SymOp::SExt) &&
          Ctx.width(Children.back()) >= Bits - B.countr_zero()) {
        F = Children.back();
        continue;
      }
      if (Op == SymOp::Extract && Ctx.node(F).Aux == 0 &&
          Ctx.width(F) >= Bits - B.countr_zero()) {
        F = Children.front();
        continue;
      }
      break;
    }
    // Shared scalar multiples can hide the power of two that makes the
    // weights nilpotent. Peel a single shared scale to expose that source;
    // shared affine chains otherwise keep their ordinary evaluation slots.
    if (Ctx.op(F) == SymOp::Mul && Ctx.numOperands(F) == 2 &&
        Ctx.isConst(Ctx.operand(F, 0))) {
      const auto Digits = Ctx.constWords(Ctx.operand(F, 0)).take_front(N);
      if (!(Digits.front() & 1)) {
        llvm::APInt Scale(Bits, Digits);
        B = B.isOne() ? std::move(Scale) : B * Scale;
        F = Ctx.operand(F, 1);
      }
    }
    // A shared scale or carrier can have other full-width consumers. Only
    // this factor can read through it when the weight discards its upper bits.
    if (Ctx.op(F) == SymOp::Concat || Ctx.op(F) == SymOp::ZExt ||
        Ctx.op(F) == SymOp::SExt) {
      const auto Low = Ctx.operands(F).back();
      if (Ctx.width(Low) >= Bits - B.countr_zero())
        F = Low;
    }
    if (Copies > 1 && B.countr_zero() >= Bits - Bits / 2) {
      // B squared is zero in this ring. The only nonconstant term of
      // (A+B*x)^m is m*A^(m-1)*B*x, including when A is even.
      const auto Others = llvm::APIntOps::pow(A, Copies - 1);
      A *= Others;
      B *= Others;
      B *= Copies;
      Copies = 1;
    }
    Words.push_back(Copies);
    AppendSource(F, Bits - B.countr_zero());
    Words.append(A.getRawData(), A.getRawData() + N);
    Words.append(B.getRawData(), B.getRawData() + N);
  }
  for (const auto &[Row, Index] : SliceRows)
    Slots[Row] = Slices[Index].Slot;
  Slots = Slots.take_front(groupAffineFactors(Slots, Words, Uses, Bits));
  Steps.back().NumArgs = Slots.size();
  Steps.back().Aux = Bits;
  return retainLiveWideSteps(Steps, Args, Uses, Constants);
}

// Lower an observed sum of scaled words to a dot product in its exact
// residue. The row stores source slots and signed word coefficients. Upper
// lanes retain their original computation wherever a second consumer needs
// them.
template <typename Step, typename Slots>
void prepareWeightedSums(
    const SymContext &Ctx, size_t NumSlots, llvm::SmallVectorImpl<Step> &Steps,
    llvm::SmallVectorImpl<uint32_t> &Args, const Slots &Slot,
    llvm::SmallVectorImpl<std::pair<uint32_t, SymRef>> &Constants) {
  bool Fused = false;
  llvm::SmallVector<uint32_t, 8> Fields, Weights;
  for (auto &St : Steps) {
    if (St.Op != SymOp::Add || !St.Aux)
      continue;
    const unsigned Demand = std::exchange(St.Aux, uint64_t(0));
    const auto Terms = Ctx.operands(St.Node);
    unsigned Shift = Demand;
    for (auto T : Terms) {
      if (Ctx.op(T) != SymOp::Mul || Ctx.numOperands(T) != 2 ||
          !Ctx.isConst(Ctx.operand(T, 0))) {
        Shift = 0;
        break;
      }
      Shift = std::min(Shift, literalSuffixZeros(Ctx, Ctx.operand(T, 0)));
    }
    if (!Shift || Shift == Demand ||
        !llvm::isUInt<32>(uint64_t(Args.size()) + 2 * uint64_t(Terms.size())))
      continue;
    const unsigned Bits = Demand - Shift,
                   Limbs = llvm::APInt::getNumWords(Demand);
    Fields.clear();
    Weights.clear();
    for (auto T : Terms) {
      const auto K = Ctx.operand(T, 0);
      const llvm::APInt Full(Demand, Ctx.constWords(K).take_front(Limbs));
      const auto Weight = Full.extractBits(Bits, Shift);
      if (!Weight.isSignedIntN(32))
        break;
      auto Word = Ctx.operand(T, 1);
      const auto Op = Ctx.op(Word);
      if (Op == SymOp::Concat || Op == SymOp::SExt || Op == SymOp::ZExt) {
        const auto Low = Ctx.operands(Word).back();
        if (Ctx.width(Low) >= Bits - Weight.countr_zero())
          Word = Low;
      }
      Fields.push_back(Slot.find(Word.index())->second - 1);
      Weights.push_back(static_cast<uint32_t>(Weight.getSExtValue()));
    }
    if (Fields.size() != Terms.size())
      continue;
    St.FirstArg = Args.size();
    St.Aux = (uint64_t(Shift) << 32) | Bits;
    Args.append(Fields.begin(), Fields.end());
    Args.append(Weights.begin(), Weights.end());
    Fused = true;
  }
  if (!Fused)
    return;
  llvm::SmallVector<uint8_t, 64> Needed(NumSlots);
  Steps.resize(retainLiveWideSteps(llvm::MutableArrayRef<Step>(Steps), Args,
                                   Needed, Constants));
}

// Multiply equal factors across each binary digit of their multiplicities.
// A square incorporates the next digit for every base at once. The schedule
// uses original operand slots, including even factors and partial high limbs.
bool preparePowerColumns(llvm::MutableArrayRef<uint32_t> Factors,
                         llvm::SmallVectorImpl<uint64_t> &Columns,
                         uint32_t &NumArgs) {
  if (std::adjacent_find(Factors.begin(), Factors.end()) == Factors.end())
    return false;
  llvm::SmallVector<std::pair<uint32_t, unsigned>, 16> Runs;
  unsigned MaxCount = 0;
  size_t Terms = 0;
  for (size_t I = 0; I != Factors.size();) {
    const size_t Begin = I;
    const auto Slot = Factors[I++];
    while (I != Factors.size() && Factors[I] == Slot)
      ++I;
    const auto Count = static_cast<unsigned>(I - Begin);
    Runs.emplace_back(Slot, Count);
    MaxCount = std::max(MaxCount, Count);
    Terms += std::popcount(Count);
  }
  const unsigned Highest = std::bit_width(MaxCount);
  if (Terms + Highest - 1 >= Factors.size())
    return false;
  size_t Out = 0;
  for (unsigned Bit = Highest; Bit--;) {
    const size_t Begin = Out;
    for (auto [Slot, Count] : Runs)
      if (Count & (1U << Bit))
        Factors[Out++] = Slot;
    Columns.push_back(Out - Begin);
  }
  NumArgs = 1 + Out;
  return true;
}

} // namespace

bool SymContext::fitsU64(SymRef R) const {
  llvm::DenseSet<uint32_t> Seen;
  llvm::SmallVector<SymRef, 32> Work{R};
  while (!Work.empty()) {
    SymRef Cur = Work.pop_back_val();
    if (!Seen.insert(Cur.index()).second)
      continue;
    if (width(Cur) > 64)
      return false;
    for (SymRef C : operands(Cur))
      Work.push_back(C);
  }
  return true;
}

llvm::APInt SymContext::eval(SymRef R,
                             llvm::ArrayRef<llvm::APInt> VarVals) const {
  SymEvalPlan Plan(*this, R);
  return Plan.eval(VarVals);
}

uint64_t SymContext::evalU64(SymRef R, llvm::ArrayRef<uint64_t> VarVals) const {
  SymEvalPlan Plan(*this, R);
  return Plan.evalU64(VarVals);
}

//===----------------------------------------------------------------------===//
// SymEvalPlan
//===----------------------------------------------------------------------===//

SymEvalPlan::SymEvalPlan(const SymContext &Ctx, SymRef Root)
    : Ctx(Ctx), Root(Root) {
  // Iterative post-order so a deeply nested expression cannot overflow the
  // stack; obfuscators emit exactly that shape on purpose.
  // Zero marks a scheduled node; completed entries contain slot + 1. One
  // table therefore tracks visitation and resolves operand slots without
  // allocating a second set for the same reachable nodes.
  llvm::SmallDenseMap<uint32_t, uint32_t,
                      limits::symbolic::kSymExprTraversalInlineBuckets>
      Slot;
  llvm::SmallVector<std::pair<SymRef, bool>, 64> Work{{Root, false}};
  llvm::SmallVector<std::pair<SymRef, uint32_t>, 64> PostOrder;
  size_t OperandCount = 0;
  uint32_t NextSlot = 0;

  while (!Work.empty()) {
    auto [Cur, Expanded] = Work.pop_back_val();
    if (Expanded) {
      const auto OutputSlot = NextSlot++;
      Slot.find(Cur.index())->second = OutputSlot + 1;
      PostOrder.emplace_back(Cur, OutputSlot);
      continue;
    }
    auto [Position, New] = Slot.try_emplace(Cur.index(), 0);
    if (!New)
      continue;
    const auto &N = Ctx.node(Cur);
    if (N.Width > 64)
      FitsU64 = false;
    // Leaves need neither operand resolution nor a second worklist visit.
    // Lower them now and keep inputs first in their original lookup order.
    if (N.Op == SymOp::Const || N.Op == SymOp::Var) {
      const auto OutputSlot = NextSlot++;
      Position->second = OutputSlot + 1;
      if (N.Op == SymOp::Const) {
        ConstantSlots.emplace_back(OutputSlot, Cur);
      } else {
        Vars.push_back(static_cast<uint32_t>(N.Aux));
        Steps.push_back({N.Op, N.Width, N.Aux, 0, 0, Cur, OutputSlot});
      }
      continue;
    }
    OperandCount += N.NumOperands;
    Work.emplace_back(Cur, true);
    for (SymRef C : Ctx.operands(Cur))
      Work.emplace_back(C, false);
  }

  // Lower to flat steps.  Operand slots are resolved here, once, so the
  // evaluation loops never touch the hash map or the DAG.
  Steps.reserve(NextSlot);
  ArgSlots.reserve(OperandCount);
  for (auto [R, OutputSlot] : PostOrder) {
    const SymNode &N = Ctx.node(R);
    Step S;
    S.Op = N.Op;
    S.Width = N.Width;
    S.Aux = N.Aux;
    // A native product has no node payload. Prepare its exact modulus once
    // for the long fold, without increasing the per-step storage.
    if (N.Op == SymOp::Mul && N.NumOperands > 2 && N.Width <= 64)
      S.Aux = ~uint64_t(0) >> (64 - N.Width);
    S.Node = R;
    S.OutputSlot = OutputSlot;
    S.FirstArg = static_cast<uint32_t>(ArgSlots.size());
    S.NumArgs = N.NumOperands;
    for (SymRef C : Ctx.operands(R))
      ArgSlots.push_back(Slot.find(C.index())->second - 1);
    Steps.push_back(S);
  }

  RootSlot = Slot.find(Root.index())->second - 1;

  // The lowering already visits every reachable variable. Retain the public
  // sorted, unique order without a second DAG walk and its temporary set.
  std::sort(Vars.begin(), Vars.end());
  Vars.erase(std::unique(Vars.begin(), Vars.end()), Vars.end());

  if (FitsU64) {
    PlanWords.resize(NextSlot);
    for (const auto &[Slot, Node] : ConstantSlots)
      PlanWords[Slot] = Ctx.node(Node).Aux;
  } else {
    NativeState = NativePreparation::Done;
    // A scaled wide product observes only a prefix of each remaining factor.
    // Other operators retain complete operands: a high bit can affect even
    // the lowest result bit of a comparison, division or right shift.
    const bool Weighted =
        prepareWidePrefixes(Ctx, Root, RootSlot, NextSlot,
                            llvm::MutableArrayRef<Step>(Steps), ArgSlots);
    if (Ctx.op(Root) == SymOp::Mul) {
      Steps.resize(
          prepareAffineFactors(Ctx, Root, llvm::MutableArrayRef<Step>(Steps),
                               ArgSlots, Slot, PlanWords, ConstantSlots));
      auto &Product = Steps.back();
      if (PlanWords.empty() && Product.Width > 64 && Product.Aux > 64 &&
          Product.NumArgs > 3) {
        auto Factors = llvm::MutableArrayRef(ArgSlots).slice(
            Product.FirstArg + 1, Product.NumArgs - 1);
        HasPowerColumns =
            preparePowerColumns(Factors, PlanWords, Product.NumArgs);
      }
    }
    if (Weighted)
      prepareWeightedSums(Ctx, NextSlot, Steps, ArgSlots, Slot, ConstantSlots);
  }
}

LLVM_ATTRIBUTE_NOINLINE void SymEvalPlan::prepareNativeReuse() {
  // One-shot callers need no extra DAG scan. Prepare residue aliases only
  // once reuse has been observed, before either evaluator reads its inputs.
  if (NativeState == NativePreparation::FirstEvaluation) {
    NativeState = NativePreparation::AwaitReuse;
    return;
  }
  NativeState = NativePreparation::Done;
  constexpr unsigned NativeBits = std::numeric_limits<uint64_t>::digits;
  unsigned AvailableZeros = 0, NeededZeros = NativeBits + 1;
  for (const auto &St : llvm::ArrayRef<Step>(Steps).drop_front(Vars.size())) {
    if (St.NumArgs < 2 || !Ctx.isConst(Ctx.operand(St.Node, 0)))
      continue;
    const auto Literal = Ctx.node(Ctx.operand(St.Node, 0)).Aux;
    if (St.Op == SymOp::Mul)
      AvailableZeros = std::min(
          NativeBits, AvailableZeros + unsigned(std::countr_zero(Literal)));
    if (St.NumArgs == 2 && preservesLowBits(St.Op)) {
      const auto Difference = St.Op == SymOp::Mul   ? Literal - 1
                              : St.Op == SymOp::And ? ~Literal
                                                    : Literal;
      const auto NeutralBits =
          std::min(St.Width, unsigned(std::countr_zero(Difference)));
      if (NeutralBits)
        NeededZeros = std::min(NeededZeros, St.Width - NeutralBits);
    }
    // Even the sum of every scale's trailing zeros is only an upper bound
    // on any one path. If it cannot hide a literal, no alias is possible.
    // A possible alias still needs the complete, shared-use demand analysis.
    if (AvailableZeros >= NeededZeros) {
      Steps.resize(prepareNativeResidues(Ctx, Root, RootSlot, PlanWords.size(),
                                         llvm::MutableArrayRef<Step>(Steps),
                                         ArgSlots));
      return;
    }
  }
}

uint64_t SymEvalPlan::evalU64(llvm::ArrayRef<uint64_t> VarVals) {
  return evalU64With(
      [&](uint32_t Id) { return Id < VarVals.size() ? VarVals[Id] : 0; });
}

namespace {

// Keep the less frequent width-dependent operators off the common evaluator's
// stack. Its caller masks the result to the declared width.
LLVM_ATTRIBUTE_NOINLINE
uint64_t evalGeneralU64(const SymContext &Ctx, SymRef Node,
                        llvm::ArrayRef<uint32_t> Args, const uint64_t *Values) {
  const auto Op = Ctx.op(Node);
  if (Op == SymOp::SExt)
    return llvm::SignExtend64(Values[Args[0]], Ctx.width(Ctx.operand(Node, 0)));
  if (Op == SymOp::Rol || Op == SymOp::Ror) {
    const unsigned Width = Ctx.width(Node);
    const unsigned Count = Values[Args[1]] % Width;
    const uint64_t Value = Values[Args[0]];
    if (!Count)
      return Value;
    const unsigned Left = Op == SymOp::Rol ? Count : Width - Count;
    return (Value << Left) | (Value >> (Width - Left));
  }
  llvm::SmallVector<llvm::APInt, 4> APArgs;
  for (size_t K = 0; K < Args.size(); ++K)
    APArgs.emplace_back(Ctx.width(Ctx.operand(Node, K)), Values[Args[K]]);
  return evalNodeAP(Ctx, Node, APArgs).getZExtValue();
}

} // namespace

uint64_t
SymEvalPlan::evalU64With(llvm::function_ref<uint64_t(uint32_t)> Lookup) {
  assert(FitsU64 && "evalU64 requires every node to fit in 64 bits");
  if (NativeState != NativePreparation::Done)
    prepareNativeReuse();

  auto mask = [](uint64_t V, uint32_t W) -> uint64_t {
    // fitsU64 already establishes 1..64 bits. Shifting ones right also
    // handles the full word without a shift by 64 or a per-step branch.
    return V & (~uint64_t(0) >> (64 - W));
  };

  const uint32_t *Args = ArgSlots.data();
  uint64_t *S = PlanWords.data();

  for (const Step &St : llvm::ArrayRef<Step>(Steps).take_front(Vars.size()))
    S[St.OutputSlot] = mask(Lookup(static_cast<uint32_t>(St.Aux)), St.Width);

  for (const Step &St : llvm::ArrayRef<Step>(Steps).drop_front(Vars.size())) {
    const auto I = St.OutputSlot;
    const uint32_t *A = Args + St.FirstArg;
    uint32_t W = St.Width;
    uint64_t Res = 0;

    switch (St.Op) {
    case SymOp::Const:
    case SymOp::Var:
      llvm_unreachable("inputs and constants are initialized before operators");
    case SymOp::Add:
      // Canonical associative nodes have at least two operands. Evaluate
      // that common pair directly, then fold any remaining operands.
      Res = S[A[0]] + S[A[1]];
      for (uint32_t K = 2; K < St.NumArgs; ++K)
        Res += S[A[K]];
      break;
    case SymOp::Mul:
      Res = S[A[0]] * S[A[1]];
      if (St.NumArgs > 2) {
        // A zero first pair remains zero modulo this node's width. Check
        // once before the tight fold; per-factor checks slow nonzero words.
        // All operand steps, including input lookups, have already run.
        if (!(Res & St.Aux))
          break;
        uint32_t K = 2;
        if (St.NumArgs - K >= 4) {
          // Independent chains avoid serial multiplication latency on long
          // products. Unsigned wraparound preserves every low result bit.
          uint64_t B = 1, C = 1, D = 1;
          do {
            Res *= S[A[K]];
            B *= S[A[K + 1]];
            C *= S[A[K + 2]];
            D *= S[A[K + 3]];
            K += 4;
          } while (St.NumArgs - K >= 4);
          Res *= (B * C) * D;
        }
        for (; K < St.NumArgs; ++K)
          Res *= S[A[K]];
      }
      break;
    case SymOp::And:
      // Every earlier slot is normalized to its declared width. These
      // bitwise operators preserve that invariant without another mask.
      Res = S[A[0]] & S[A[1]];
      for (uint32_t K = 2; K < St.NumArgs; ++K)
        Res &= S[A[K]];
      S[I] = Res;
      continue;
    case SymOp::Or:
      Res = S[A[0]] | S[A[1]];
      for (uint32_t K = 2; K < St.NumArgs; ++K)
        Res |= S[A[K]];
      S[I] = Res;
      continue;
    case SymOp::Xor:
      Res = S[A[0]] ^ S[A[1]];
      for (uint32_t K = 2; K < St.NumArgs; ++K)
        Res ^= S[A[K]];
      S[I] = Res;
      continue;
    case SymOp::Not:
      Res = ~S[A[0]];
      break;
    case SymOp::Shl: {
      uint64_t Sh = S[A[1]];
      Res = Sh >= W ? 0 : (S[A[0]] << Sh);
      break;
    }
    case SymOp::LShr: {
      uint64_t Sh = S[A[1]];
      S[I] = Sh >= W ? 0 : (S[A[0]] >> Sh);
      continue;
    }
    case SymOp::AShr: {
      uint64_t V = S[A[0]], Sh = S[A[1]];
      bool Neg = (V >> (W - 1)) & 1;
      if (Sh == 0)
        Res = V;
      else if (Sh >= W)
        Res = Neg ? ~uint64_t(0) : 0;
      else
        Res = Neg ? ((V >> Sh) | ~((uint64_t(1) << (W - Sh)) - 1)) : (V >> Sh);
      break;
    }
    case SymOp::UDiv: {
      uint64_t X = S[A[0]], Y = S[A[1]];
      Res = Y == 0 ? ~uint64_t(0) : (X / Y);
      break;
    }
    case SymOp::URem: {
      uint64_t X = S[A[0]], Y = S[A[1]];
      S[I] = Y == 0 ? X : (X % Y);
      continue;
    }
    case SymOp::Eq:
      S[I] = S[A[0]] == S[A[1]];
      continue;
    case SymOp::Ult:
      S[I] = S[A[0]] < S[A[1]];
      continue;
    case SymOp::Ule:
      S[I] = S[A[0]] <= S[A[1]];
      continue;
    case SymOp::Ite:
      S[I] = S[A[0]] ? S[A[1]] : S[A[2]];
      continue;
    case SymOp::ZExt:
      S[I] = S[A[0]];
      continue;
    case SymOp::Extract:
      Res = S[A[0]] >> St.Aux;
      break;
    default: {
      Res = evalGeneralU64(Ctx, St.Node, {A, St.NumArgs}, S);
      break;
    }
    }

    S[I] = mask(Res, W);
  }

  return PlanWords[RootSlot];
}

llvm::APInt SymEvalPlan::eval(llvm::ArrayRef<llvm::APInt> VarVals) {
  return evalWith([&](uint32_t Id) -> const llvm::APInt * {
    return Id < VarVals.size() ? &VarVals[Id] : nullptr;
  });
}

namespace {

template <typename GetArgument>
void evalNodeAPImpl(const SymContext &Ctx, SymRef R, size_t NumArgs,
                    llvm::APInt &Result, GetArgument &&Arg) {
  const SymNode &N = Ctx.node(R);
  uint32_t W = N.Width;
  // Reuse the prepared output's allocation. Operand slots precede the
  // output, so assigning the first operand cannot overwrite another input.
  auto Start = [&](uint64_t Identity) {
    if (NumArgs)
      Result = Arg(0);
    else
      Result = llvm::APInt(W, Identity, true);
  };

  switch (N.Op) {
  case SymOp::Const:
    Result = Ctx.constValue(R);
    return;
  case SymOp::Var:
    Result = llvm::APInt(W, 0);
    return;
  case SymOp::Add: {
    Start(0);
    for (size_t I = 1; I < NumArgs; ++I)
      Result += Arg(I);
    return;
  }
  case SymOp::Mul: {
    if (W > 64 && NumArgs == 2 && Ctx.isConst(Ctx.operand(R, 0))) {
      if (detail::multiplyByShortScale(Arg(0), Arg(1), Result))
        return;
      // A wide literal may be dense while the evaluated argument is a
      // short signed scale, including the zero and all-one Boolean corners.
      if (Arg(0).getNumWords() >=
              2 * ::neverd::limits::symbolic::kSymExprMinProductLimbReduction &&
          detail::multiplyByShortScale(Arg(1), Arg(0), Result))
        return;
    }
    Start(1);
    for (size_t I = 1; I < NumArgs && !Result.isZero(); ++I)
      Result *= Arg(I);
    return;
  }
  case SymOp::And: {
    Start(UINT64_MAX);
    for (size_t I = 1; I < NumArgs; ++I)
      Result &= Arg(I);
    return;
  }
  case SymOp::Or: {
    Start(0);
    for (size_t I = 1; I < NumArgs; ++I)
      Result |= Arg(I);
    return;
  }
  case SymOp::Xor: {
    Start(0);
    for (size_t I = 1; I < NumArgs; ++I)
      Result ^= Arg(I);
    return;
  }
  case SymOp::Not:
    Result = Arg(0);
    Result.flipAllBits();
    return;
  case SymOp::Shl:
    Result = Arg(0);
    Result <<= unsigned(Arg(1).getLimitedValue(W));
    return;
  case SymOp::LShr:
    Result = Arg(0);
    Result.lshrInPlace(unsigned(Arg(1).getLimitedValue(W)));
    return;
  case SymOp::AShr:
    Result = Arg(0);
    Result.ashrInPlace(unsigned(Arg(1).getLimitedValue(W)));
    return;
  case SymOp::UDiv:
    Result = Arg(1).isZero() ? llvm::APInt::getAllOnes(W) : Arg(0).udiv(Arg(1));
    return;
  case SymOp::SDiv:
    if (Arg(1).isZero()) {
      Result = Arg(0).isNonNegative() ? llvm::APInt::getAllOnes(W)
                                      : llvm::APInt(W, 1);
      return;
    }
    if (Arg(0).isMinSignedValue() && Arg(1).isAllOnes()) {
      Result = Arg(0);
      return;
    }
    Result = Arg(0).sdiv(Arg(1));
    return;
  case SymOp::URem:
    Result = Arg(1).isZero() ? Arg(0) : Arg(0).urem(Arg(1));
    return;
  case SymOp::SRem:
    if (Arg(1).isZero()) {
      Result = Arg(0);
      return;
    }
    if (Arg(0).isMinSignedValue() && Arg(1).isAllOnes()) {
      Result = llvm::APInt(W, 0);
      return;
    }
    Result = Arg(0).srem(Arg(1));
    return;
  case SymOp::Rol:
    Result = Arg(0).rotl(Arg(1).urem(W));
    return;
  case SymOp::Ror:
    Result = Arg(0).rotr(Arg(1).urem(W));
    return;
  case SymOp::Extract:
    Result = Arg(0).extractBits(W, static_cast<uint32_t>(N.Aux));
    return;
  case SymOp::Concat: {
    if (Result.getBitWidth() != W)
      Result = llvm::APInt(W, 0);
    unsigned End = W;
    for (size_t I = 0; I < NumArgs; ++I) {
      const auto &Lane = Arg(I);
      const unsigned Bits = Lane.getBitWidth();
      End -= Bits;
      if (End % 64 == 0) {
        Result.insertBits(Lane, End);
        continue;
      }
      // APInt's arbitrary-width unaligned insertion walks individual bits.
      // Each word insertion touches at most two destination limbs.
      const auto *Words = Lane.getRawData();
      for (unsigned J = 0; J < Lane.getNumWords(); ++J) {
        const unsigned Offset = J * 64;
        Result.insertBits(Words[J], End + Offset, std::min(64u, Bits - Offset));
      }
    }
    return;
  }
  case SymOp::ZExt:
    Result = Arg(0).zext(W);
    return;
  case SymOp::SExt:
    Result = Arg(0).sext(W);
    return;
  case SymOp::Ite:
    Result = Arg(0).isZero() ? Arg(2) : Arg(1);
    return;
  case SymOp::Eq:
    Result = llvm::APInt(1, Arg(0) == Arg(1));
    return;
  case SymOp::Ult:
    Result = llvm::APInt(1, Arg(0).ult(Arg(1)));
    return;
  case SymOp::Ule:
    Result = llvm::APInt(1, Arg(0).ule(Arg(1)));
    return;
  case SymOp::Slt:
    Result = llvm::APInt(1, Arg(0).slt(Arg(1)));
    return;
  case SymOp::Sle:
    Result = llvm::APInt(1, Arg(0).sle(Arg(1)));
    return;
  }
  llvm_unreachable("unhandled SymOp in evalNodeAP");
}

// The plan gives X and Out distinct slots. The one-word wrap stays
// inline. For a short run reuse the plan's
// destination. Per-limb insertions get expensive near a half turn.
LLVM_ATTRIBUTE_NOINLINE
void rotateWide(llvm::APInt &Out, const llvm::APInt &X, unsigned Right) {
  const unsigned Width = X.getBitWidth(), Left = Width - Right;
  if (std::min(Left, Right) <=
      ::neverd::limits::symbolic::kSymEvalShortRotationBits) {
    Out = X;
    if (Right <= Left) {
      Out.lshrInPlace(Right);
      for (unsigned J = 0; J < Right; J += 64)
        Out.insertBits(X.getRawData()[J / 64], Left + J,
                       std::min(64u, Right - J));
    } else {
      Out <<= Left;
      for (unsigned J = 0; J < Left; J += 64) {
        const auto Bits = std::min(64u, Left - J);
        Out.insertBits(X.extractBitsAsZExtValue(Bits, Right + J), J, Bits);
      }
    }
    return;
  }
  // Both parts exceed a word. Copy each run using its constant bit
  // displacement, joining just the single word that straddles the wrap.
  const uint64_t *In = X.getRawData();
  llvm::SmallVector<uint64_t, 0> Storage;
  Storage.resize_for_overwrite(X.getNumWords());
  auto Copy = [&](unsigned Offset, unsigned Start, unsigned Count) {
    const unsigned Shift = Start % 64;
    const auto *Src = In + Start / 64;
    auto *Dst = Storage.data() + Offset;
    if (!Shift) {
      std::copy_n(Src, Count, Dst);
      return;
    }
    for (unsigned J = 0; J < Count; ++J)
      Dst[J] = (Src[J] >> Shift) | (Src[J + 1] << (64 - Shift));
  };
  unsigned I = Left / 64;
  Copy(0, Right, I);
  const unsigned Tail = Left % 64;
  if (Tail) {
    Storage[I++] =
        X.extractBitsAsZExtValue(Tail, Width - Tail) | (In[0] << Tail);
  }
  // The last partial word may read up to 63 bits beyond Right.
  // Left>64 keeps the entire read in the source. APInt masks the top.
  Copy(I, (64 - Tail) % 64, X.getNumWords() - I);
  Out = llvm::APInt(Width, Storage);
}

// Small signed digits and high windows often leave the middle of a
// multiplier filled with zeroes or ones. In base B = 2^64, a run of
// ones in limbs [1, End) contributes B^End - B. No higher limb of
// either product can affect the requested prefix.
bool multiplyFilledPrefix(uint64_t *Out, const uint64_t *A, const uint64_t *B,
                          unsigned Words) {
  const auto Fill = B[1];
  if (Fill && Fill != UINT64_MAX)
    return false;
  unsigned End = 2;
  while (End < Words && B[End] == Fill)
    ++End;
  // The high window may straddle a limb boundary.
  if (Words - End > 2)
    return false;
  llvm::APInt::tcMultiplyPart(Out, A, B[0], 0, Words, Words, false);
  if (Fill)
    llvm::APInt::tcSubtract(Out + 1, A, 0, Words - 1);
  for (unsigned I = End; I < Words; ++I) {
    // B[End] differs from Fill, so adding the carry cannot overflow.
    const auto K = B[I] + (Fill && I == End);
    llvm::APInt::tcMultiplyPart(Out + I, A, K, 0, Words - I, Words - I, true);
  }
  return true;
}

// Compute only columns that survive truncation. Out is disjoint from both
// inputs; the inputs may coincide for a square. Non-word-aligned top bits
// are masked by the APInt constructor or insertBits at the caller.
void multiplyPrefix(uint64_t *Out, const uint64_t *A, const uint64_t *B,
                    unsigned Words) {
  if (Words >= ::neverd::limits::symbolic::kSymExprMinMultiLimbProductWords &&
      (multiplyFilledPrefix(Out, A, B, Words) ||
       multiplyFilledPrefix(Out, B, A, Words)))
    return;
#if defined(__SIZEOF_INT128__)
  using Wide = __uint128_t;
  unsigned Left = Words, Right = Words;
  while (Left && !A[Left - 1])
    --Left;
  while (Right && !B[Right - 1])
    --Right;
  if (!Left || !Right) {
    std::fill_n(Out, Words, 0);
    return;
  }
  Wide Carry = 0;
  for (unsigned K = 0; K < Words; ++K) {
    // Each diagonal has at most Words products. Count overflows out of
    // bit 127 separately; they enter the next carry at bit 64. Use two
    // independent accumulators to shorten the dependency chain.
    Wide Even = Carry, Odd = 0;
    uint64_t Wraps = 0;
    auto Add = [&](Wide &Sum, Wide Value) {
      Sum += Value;
      Wraps += Sum < Value;
    };
    unsigned I = K < Right ? 0 : K + 1 - Right;
    const unsigned End = std::min(K + 1, Left);
    for (; I + 1 < End; I += 2) {
      Add(Even, Wide(A[I]) * B[K - I]);
      Add(Odd, Wide(A[I + 1]) * B[K - I - 1]);
    }
    if (I < End)
      Add(Even, Wide(A[I]) * B[K - I]);
    Add(Even, Odd);
    Out[K] = static_cast<uint64_t>(Even);
    Carry = (Even >> 64) | (Wide(Wraps) << 64);
  }
#else
  llvm::APInt::tcMultiply(Out, A, B, Words);
#endif
}

// multiplyPrefix writes the low words into a disjoint destination. Alternating
// the buffers avoids allocating a full-width APInt for each factor.
llvm::APInt multiplyLowWords(llvm::ArrayRef<llvm::APInt> Values,
                             llvm::ArrayRef<uint32_t> Factors, unsigned Bits,
                             llvm::ArrayRef<uint64_t> Columns = {}) {
  const unsigned Words = llvm::APInt::getNumWords(Bits);
  llvm::SmallVector<uint64_t, 16> Storage;
  Storage.resize_for_overwrite(2 * size_t(Words));
  auto *Product = Storage.data();
  auto *Next = Product + Words;
  std::copy_n(Values[Factors.front()].getRawData(), Words, Product);
  auto Multiply = [&](const uint64_t *Right) {
    multiplyPrefix(Next, Product, Right, Words);
    std::swap(Product, Next);
  };
  const auto First = Columns.empty() ? Factors.size() : Columns.front();
  for (auto Slot : Factors.slice(1, First - 1))
    Multiply(Values[Slot].getRawData());
  if (!Columns.empty()) {
    Factors = Factors.drop_front(First);
    for (auto Count : Columns.drop_front()) {
      Multiply(Product);
      for (auto Slot : Factors.take_front(Count))
        Multiply(Values[Slot].getRawData());
      Factors = Factors.drop_front(Count);
    }
  }
  return llvm::APInt(Bits, llvm::ArrayRef(Product, Words));
}
// The low (Width - Bits) bits of Scale are zero. Multiply just its
// remaining bits and restore the scale in the original ring.
llvm::APInt multiplyShiftedPrefix(const llvm::APInt &Scale,
                                  const llvm::APInt &Prefix) {
  const unsigned Bits = Prefix.getBitWidth();
  const unsigned Shift = Scale.getBitWidth() - Bits;
  if (Bits <= 64) {
    const uint64_t Unit = Scale.extractBitsAsZExtValue(Bits, Shift);
    llvm::APInt Result(Scale.getBitWidth(), 0);
    Result.insertBits(Unit * Prefix.getZExtValue(), Shift, Bits);
    return Result;
  }
  const unsigned N = Prefix.getNumWords();
  llvm::SmallVector<uint64_t, 8> Scratch(2 * size_t(N));
  auto *High = Scratch.data(), *Product = High + N;
  llvm::APInt::tcExtract(High, N, Scale.getRawData(), Bits, Shift);
  multiplyPrefix(Product, High, Prefix.getRawData(), N);
  llvm::APInt Result(Scale.getBitWidth(), 0);
  for (unsigned I = 0; I < N; ++I) {
    const unsigned Offset = I * 64;
    Result.insertBits(Product[I], Shift + Offset, std::min(64u, Bits - Offset));
  }
  return Result;
}

// Evaluate the literal affine factors directly in their common modulus.
// All three products use disjoint buffers, including arbitrary partial limbs.
llvm::APInt evaluateAffineFactors(llvm::ArrayRef<llvm::APInt> Values,
                                  llvm::ArrayRef<uint32_t> Sources,
                                  llvm::ArrayRef<uint64_t> Coefficients,
                                  unsigned Bits) {
  // The low word of every Horner step is exact modulo 2^Bits.
  if (Bits <= 64) {
    uint64_t Product = 1;
    for (auto I : Sources.drop_front()) {
      const auto Repeat = Coefficients.front();
      const size_t Header = Repeat ? 1 : 2;
      const unsigned Degree = Repeat ? 1 : Coefficients[1];
      const auto Row = Coefficients.slice(Header, Degree + 1);
      const uint64_t X = Values[I].getRawData()[0];
      uint64_t Factor = Row.back();
      for (size_t J = Degree; J; --J)
        Factor = Factor * X + Row[J - 1];
      for (uint64_t K = 0, Count = Repeat ? Repeat : 1; K < Count; ++K)
        Product *= Factor;
      Coefficients = Coefficients.drop_front(Header + Degree + 1);
    }
    return multiplyShiftedPrefix(Values[Sources.front()],
                                 llvm::APInt(Bits, Product, false, true));
  }
  const unsigned N = llvm::APInt::getNumWords(Bits);
  llvm::SmallVector<uint64_t, 32> Storage(4 * size_t(N), 0);
  auto *Product = Storage.data(), *Next = Product + N;
  auto *Factor = Next + N, *Padded = Factor + N;
  Product[0] = 1;
  for (auto I : Sources.drop_front()) {
    const auto &X = Values[I];
    const auto *Raw = X.getRawData();
    if (X.getNumWords() < N) {
      std::copy_n(Raw, X.getNumWords(), Padded);
      std::fill(Padded + X.getNumWords(), Padded + N, 0);
      Raw = Padded;
    }
    const auto Repeat = Coefficients.front();
    Coefficients = Coefficients.drop_front();
    const unsigned Degree = Repeat ? 1 : Coefficients.front();
    if (!Repeat)
      Coefficients = Coefficients.drop_front();
    llvm::APInt::tcMultiply(Factor, Raw, Coefficients.data() + Degree * N, N);
    for (unsigned K = Degree - 1; K != 0; --K) {
      llvm::APInt::tcAdd(Factor, Coefficients.data() + K * N, 0, N);
      llvm::APInt::tcMultiply(Next, Raw, Factor, N);
      std::swap(Factor, Next);
    }
    llvm::APInt::tcAdd(Factor, Coefficients.data(), 0, N);
    for (uint64_t K = 0, Count = Repeat ? Repeat : 1; K < Count; ++K) {
      llvm::APInt::tcMultiply(Next, Product, Factor, N);
      std::swap(Product, Next);
    }
    Coefficients = Coefficients.drop_front((Degree + 1) * N);
  }
  const auto &Scale = Values[Sources.front()];
  return multiplyShiftedPrefix(Scale,
                               llvm::APInt(Bits, llvm::ArrayRef(Product, N)));
}

void evaluateWeightedSum(llvm::APInt &Result,
                         llvm::ArrayRef<llvm::APInt> Values,
                         const uint32_t *Slots, size_t Count, unsigned Shift,
                         unsigned Bits) {
  auto Weight = [&](size_t I) {
    return std::bit_cast<int32_t>(Slots[Count + I]);
  };
  if (Bits <= 64) {
    uint64_t Sum = 0;
    for (size_t I = 0; I < Count; ++I)
      Sum += uint64_t(int64_t(Weight(I))) * Values[Slots[I]].getRawData()[0];
    Result.insertBits(Sum, Shift, Bits);
    return;
  }
  const unsigned N = llvm::APInt::getNumWords(Bits);
  llvm::SmallVector<uint64_t, 8> Sums(2 * size_t(N), 0);
  llvm::SmallVector<uint64_t, 4> Padded;
  // Accumulate both signs as unsigned limbs, then subtract in the same ring.
  auto *Positive = Sums.data(), *Negative = Positive + N;
  for (size_t I = 0; I < Count; ++I) {
    const auto &Value = Values[Slots[I]];
    const auto *Raw = Value.getRawData();
    if (Value.getNumWords() < N) {
      Padded.assign(Raw, Raw + Value.getNumWords());
      Padded.resize(N, 0);
      Raw = Padded.data();
    }
    const int64_t K = Weight(I);
    llvm::APInt::tcMultiplyPart(K < 0 ? Negative : Positive, Raw,
                                K < 0 ? -K : K, 0, N, N, true);
  }
  llvm::APInt::tcSubtract(Positive, Negative, 0, N);
  for (unsigned I = 0; I < N; ++I) {
    const unsigned Start = I * 64;
    Result.insertBits(Positive[I], Shift + Start, std::min(64u, Bits - Start));
  }
}

} // namespace

llvm::APInt SymEvalPlan::evalWith(
    llvm::function_ref<const llvm::APInt *(uint32_t)> Lookup) {
  if (NativeState != NativePreparation::Done)
    prepareNativeReuse();
  const bool PreparedProduct = !FitsU64 && !PlanWords.empty();
  const auto OrdinarySteps = llvm::ArrayRef(Steps).drop_back(PreparedProduct);
  // Native-width measurements never use APInt scratch. Allocate it only
  // when this entry point is called, retaining it for subsequent evaluations.
  if (ScratchAP.empty()) {
    ScratchAP.resize(numSteps());
    // Complete immutable slots before invoking an external input lookup.
    // A lookup may throw; the same plan must remain usable on the next call.
    for (const auto &[Slot, Node] : ConstantSlots)
      ScratchAP[Slot] = Ctx.constValue(Node);
    // Prefix slots fit in APInt's inline word. Their scaled-product consumers
    // multiply the complete prefix before restoring the wide coefficient;
    // every other full-width use already prevented this narrowing.
    for (const Step &St : OrdinarySteps)
      if (St.Width <= 64 && preservesLowBits(St.Op))
        ScratchAP[St.OutputSlot] = llvm::APInt(St.Width, 0);
      else if ((St.Width < Ctx.width(St.Node) &&
                (St.Op == SymOp::Mul || St.Op == SymOp::Add ||
                 St.Op == SymOp::ZExt || St.Op == SymOp::SExt)) ||
               (St.Op == SymOp::Add && St.Aux) ||
               (St.Op == SymOp::Mul && St.Aux && St.Aux <= 64))
        ScratchAP[St.OutputSlot] = llvm::APInt(Ctx.width(St.Node), 0);
  }
  for (const Step &St : OrdinarySteps) {
    const auto I = St.OutputSlot;
    const uint32_t *A = ArgSlots.data() + St.FirstArg;

    if (St.Op == SymOp::Var) {
      const llvm::APInt *V = Lookup(static_cast<uint32_t>(St.Aux));
      if (V && V->getBitWidth() == St.Width)
        ScratchAP[I] = *V;
      else
        ScratchAP[I] = V ? V->zextOrTrunc(St.Width) : llvm::APInt(St.Width, 0);
      continue;
    }

    // A nonzero rotation payload is already the exact right displacement,
    // including every limb of the original amount. Reuse the destination
    // when the wrapped lane fits in one word.
    if ((St.Op == SymOp::Ror || St.Op == SymOp::Rol) && St.Aux) {
      const auto &X = ScratchAP[A[0]];
      const unsigned Right = unsigned(St.Aux), Left = St.Width - Right;
      auto &Out = ScratchAP[I];
      if (Right <= 64) {
        Out = X;
        Out.lshrInPlace(Right);
        Out.insertBits(X.getRawData()[0], Left, Right);
      } else if (Left <= 64) {
        Out = X;
        Out <<= Left;
        Out.insertBits(X.extractBitsAsZExtValue(Left, Right), 0, Left);
      } else {
        rotateWide(Out, X, Right);
      }
      continue;
    }

    if (St.Op == SymOp::Extract && St.Width <= 64) {
      const auto &Word = ScratchAP[A[0]];
      ScratchAP[I] =
          llvm::APInt(St.Width, Word.extractBitsAsZExtValue(St.Width, St.Aux));
      continue;
    }

    if (St.Op == SymOp::Add && St.Aux) {
      evaluateWeightedSum(ScratchAP[I], ScratchAP, A, St.NumArgs, St.Aux >> 32,
                          uint32_t(St.Aux));
      continue;
    }

    if (St.Width <= 64 && preservesLowBits(St.Op)) {
      auto Word = [&](size_t K) { return ScratchAP[A[K]].getRawData()[0]; };
      uint64_t Value = Word(0);
      switch (St.Op) {
      case SymOp::Add:
        for (size_t K = 1; K < St.NumArgs; ++K)
          Value += Word(K);
        break;
      case SymOp::Mul:
        for (size_t K = 1; K < St.NumArgs; ++K)
          Value *= Word(K);
        break;
      case SymOp::And:
        for (size_t K = 1; K < St.NumArgs; ++K)
          Value &= Word(K);
        break;
      case SymOp::Or:
        for (size_t K = 1; K < St.NumArgs; ++K)
          Value |= Word(K);
        break;
      case SymOp::Xor:
        for (size_t K = 1; K < St.NumArgs; ++K)
          Value ^= Word(K);
        break;
      case SymOp::Not:
        Value = ~Value;
        break;
      default:
        llvm_unreachable("not a low-prefix operator");
      }
      ScratchAP[I] = Value & (~uint64_t(0) >> (64 - St.Width));
      continue;
    }

    if (St.Op == SymOp::Mul && St.Aux) {
      if (unsigned Distance = St.Aux >> 32) {
        const uint64_t L = ScratchAP[A[0]].getRawData()[0];
        auto &Product = ScratchAP[I];
        Product = ScratchAP[A[1]];
        if (L >> 63) {
          Product *= -L;
          Product.negate();
        } else {
          Product *= L;
        }
        Product -= Product.shl(Distance);
        continue;
      }
      // Evaluate the remaining factors in their common low-bit modulus.
      // Only the coefficient needs its original width to restore the result.
      const unsigned Bits = St.Aux;
      if (Bits <= 64) {
        uint64_t Product = ScratchAP[A[1]].getRawData()[0];
        for (size_t K = 2; K < St.NumArgs; ++K)
          Product *= ScratchAP[A[K]].getRawData()[0];
        // These are the only bits of the coefficient that can reach a user.
        const unsigned Shift = St.Width - Bits;
        const auto Unit = ScratchAP[A[0]].extractBitsAsZExtValue(Bits, Shift);
        // This fixed slice is the only part of the zero-initialized output
        // slot written by any assignment.
        ScratchAP[I].insertBits(Unit * Product, Shift, Bits);
      } else {
        ScratchAP[I] = ScratchAP[A[0]];
        auto Prefix =
            St.NumArgs == 2
                ? ScratchAP[A[1]].zextOrTrunc(Bits)
                : multiplyLowWords(ScratchAP, {A + 1, St.NumArgs - 1}, Bits);
        const unsigned Shift = St.Width - Bits;
        if (ScratchAP[I].countr_zero() >= Shift) {
          ScratchAP[I] = multiplyShiftedPrefix(ScratchAP[I], Prefix);
        } else {
          ScratchAP[I] *= Prefix.zext(St.Width);
        }
      }
      continue;
    }

    if ((St.Op == SymOp::Mul || St.Op == SymOp::Add || St.Op == SymOp::ZExt ||
         St.Op == SymOp::SExt) &&
        St.Width < Ctx.width(St.Node)) {
      // Only this prefix changes between assignments. Keep the declared
      // width and the zero padding for ordinary users of the scratch slot.
      auto V = St.Op == SymOp::SExt ? ScratchAP[A[0]].sextOrTrunc(St.Width)
                                    : ScratchAP[A[0]].zextOrTrunc(St.Width);
      if (St.Op == SymOp::Mul)
        V *= ScratchAP[A[1]].zextOrTrunc(St.Width);
      if (St.Op == SymOp::Add)
        for (size_t K = 1; K < St.NumArgs; ++K)
          V += ScratchAP[A[K]].zextOrTrunc(St.Width);
      ScratchAP[I].insertBits(V, 0);
      continue;
    }

    // Use the truncated convolution on flat products and wide pairs.
    // Binary literals keep the short-scale path in evalNodeAPImpl.
    if (St.Op == SymOp::Mul && St.Width > 64) {
      const bool Literal = Ctx.isConst(Ctx.operand(St.Node, 0));
      if (St.NumArgs > 2 && Literal && ScratchAP[A[0]].isNegative() &&
          ScratchAP[A[0]].isSignedIntN(64)) {
        // The leading ones are sign extension, not additional partial
        // products. Multiply by the magnitude and negate at full width.
        auto V = multiplyLowWords(ScratchAP, {A + 1, St.NumArgs - 1}, St.Width);
        V *= -ScratchAP[A[0]].getRawData()[0];
        V.negate();
        ScratchAP[I] = std::move(V);
        continue;
      }
      if (St.NumArgs > 2 ||
          (!Literal && llvm::APInt::getNumWords(St.Width) >=
                           2 * ::neverd::limits::symbolic::
                                   kSymExprMinProductLimbReduction)) {
        ScratchAP[I] = multiplyLowWords(ScratchAP, {A, St.NumArgs}, St.Width);
        continue;
      }
    }

    // Every operand precedes this output slot. Read it directly through
    // the shared operator evaluator instead of copying wide APInts into a
    // temporary argument vector for every step and validation assignment.
    evalNodeAPImpl(
        Ctx, St.Node, St.NumArgs, ScratchAP[I],
        [&](size_t K) -> const llvm::APInt & { return ScratchAP[A[K]]; });
  }

  if (PreparedProduct) {
    const auto &St = Steps.back();
    if (HasPowerColumns) {
      const auto Slots =
          llvm::ArrayRef(ArgSlots).slice(St.FirstArg, St.NumArgs);
      return multiplyShiftedPrefix(
          ScratchAP[Slots.front()],
          multiplyLowWords(ScratchAP, Slots.drop_front(), St.Aux, PlanWords));
    }
    return evaluateAffineFactors(
        ScratchAP, llvm::ArrayRef(ArgSlots).slice(St.FirstArg, St.NumArgs),
        PlanWords, St.Aux);
  }
  return ScratchAP[RootSlot];
}

llvm::APInt evalNodeAP(const SymContext &Ctx, SymRef R,
                       llvm::ArrayRef<llvm::APInt> Args) {
  llvm::APInt Result;
  evalNodeAPImpl(Ctx, R, Args.size(), Result,
                 [&](size_t I) -> const llvm::APInt & { return Args[I]; });
  return Result;
}

} // namespace neverd::symbolic
