//===- SBFCallXPath.cpp - Path-conditional CALLX bounds ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sbf/analysis/SBFCallXPath.h"

#include "SBFCallXRouteFacts.h"

#include "neverd/sbf/SBFConstants.h"
#include "neverd/sbf/analysis/SBFAnalysisLimits.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFSemantics.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Instructions.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>

namespace neverd::sbf {
namespace {

using Cmp = llvm::CmpInst;
using Range = llvm::ConstantRange;
using Kind = RegisterValue::Kind;

Cmp::Predicate predicate(Operation Op) {
  switch (Op) {
  case Operation::Eq:
    return Cmp::ICMP_EQ;
  case Operation::Ne:
    return Cmp::ICMP_NE;
  case Operation::UGt:
    return Cmp::ICMP_UGT;
  case Operation::UGe:
    return Cmp::ICMP_UGE;
  case Operation::ULt:
    return Cmp::ICMP_ULT;
  case Operation::ULe:
    return Cmp::ICMP_ULE;
  case Operation::SGt:
    return Cmp::ICMP_SGT;
  case Operation::SGe:
    return Cmp::ICMP_SGE;
  case Operation::SLt:
    return Cmp::ICMP_SLT;
  case Operation::SLe:
    return Cmp::ICMP_SLE;
  default:
    return Cmp::BAD_ICMP_PREDICATE;
  }
}

/// A live register is a copy of one value, possibly displaced modulo 2^64.
/// Restrict the original value, not just the register used by the branch.
/// Keeping a copy of the domain on each live view avoids retaining dead
/// definitions. An inexact intersection can only lose a contradiction.
class PathConditions {
  struct View {
    size_t Origin = 0;
    uint64_t Offset = 0;
    std::optional<Range> Domain;
    std::optional<size_t> RestrictedAt;
    // Zero in this OR result implies zero in this view, not in a
    // later value assigned to the same register.
    size_t ZeroIf = 0;

    bool sameValue(const View &Other) const {
      return Origin && Origin == Other.Origin && Offset == Other.Offset;
    }
  };

  // A repeated frame load reads the same bits until a possible
  // memory effect or a change of frame. No assumption about aliasing
  // is needed: even an unknown store ends this interval.
  llvm::SmallDenseMap<int, View, 4> Loads;

  // Only the optional guarded-join replay follows a saved argument.
  // Its route must already have proved the same target without this fact.
  callx::RouteFacts::JoinedGuard *Probe;
  struct Spill {
    RegisterValue Address;
    View Value;
  };
  std::optional<Spill> LastSpill;

  // A validator can return a narrow field via a caller spill. Its
  // consumer may reload the same field through a displaced copy of the
  // input pointer instead of using that spill. Track one input identity
  // and one private frame copy. This is not a memory value for CALLX.
  struct CheckedField {
    size_t Base;
    uint64_t Offset;
    unsigned Width;
    View Scalar;
    uint64_t Spill = 0;
    unsigned Bytes = 0;
  };
  std::optional<CheckedField> Field;
  const size_t PrivateBytes;

  struct Comparison {
    size_t Left;
    size_t Right;
    uint64_t LeftOffset;
    uint64_t RightOffset;
    Cmp::Predicate Predicate;
    size_t Step;

    bool contradicts(const View &A, const View &B, Cmp::Predicate Pred) const {
      if (Left != A.Origin || Right != B.Origin)
        return false;
      if (LeftOffset == A.Offset && RightOffset == B.Offset)
        return llvm::ICmpInst::isImpliedByMatchingCmp(Predicate, Pred) == false;
      // Equal displacements preserve disequality, not ordering.
      return Pred == Cmp::ICMP_EQ && Cmp::isFalseWhenEqual(Predicate) &&
             LeftOffset - RightOffset == A.Offset - B.Offset;
    }
  };
  std::optional<Comparison> Previous;
  std::array<View, kRegisterCount> Views{};
  using Saved = std::array<View, kCalleeSavedRegisterCount>;
  llvm::SmallVector<Saved, 4> Callers;
  size_t Next = 1;

  // The low word of (i + k) * s + d. A zero Base represents a
  // bounded remainder in place of i*s, with the same k*s + d.
  // No information about the upper half is implied.
  struct Word {
    size_t Base, Stride;
    uint32_t Multiple, Bias, Maximum;
    bool High = false;
  };
  struct WordGuard {
    Word Value;
    Range Allowed;
    size_t Step;
  };
  struct Products {
    std::array<std::optional<Word>, kRegisterCount> Registers;
    std::optional<WordGuard> Last, Previous;
  };
  std::optional<Products> Scaled;

  void transferWord(const MedInstruction &I, const MachineState &M) {
    const auto Op = I.Op;
    const bool Reg = I.Form == OperandForm::DstSrc;
    const bool Wide = I.Width == kDoubleWordBitWidth;
    const bool Product = Wide && Reg && Op == Operation::Mul &&
                         M[I.Src].ValueKind == Kind::Unknown &&
                         M[I.Dst].ValueKind == Kind::Unknown;
    const bool Remainder =
        Wide && Reg && Op == Operation::URem && !I.Semantics.SwapOperands &&
        M[I.Dst].ValueKind == Kind::Constant && M[I.Dst].Value < UINT32_MAX;
    if (!Scaled) {
      if (!Product && !Remainder)
        return;
      Scaled.emplace();
    }
    auto &Dest = Scaled->Registers[I.Dst];
    if (Wide && Reg && Op == Operation::Mov) {
      Dest = Scaled->Registers[I.Src];
      return;
    }
    if ((Product || Remainder) && !view(I.Src).Offset) {
      const auto Stride = view(I.Src).Origin;
      if (Product) {
        const auto &Index = view(I.Dst);
        Dest = Word{Index.Origin, Stride, uint32_t(Index.Offset), 0, 0};
      } else
        Dest = Word{0, Stride, 0, 0, uint32_t(M[I.Dst].Value)};
      return;
    }
    if (!Dest)
      return;
    if (Wide && I.Form == OperandForm::DstImm && I.Immediate == kWordBitWidth &&
        ((!Dest->High && Op == Operation::LSh) ||
         (Dest->High && (Op == Operation::RSh || Op == Operation::ARSh)))) {
      Dest->High = !Dest->High;
      return;
    }
    if (Wide && !Dest->High &&
        (Op == Operation::Add ||
         (Op == Operation::Sub && !I.Semantics.SwapOperands))) {
      const uint32_t Delta = Op == Operation::Add ? 1 : -1;
      if (!Reg || M[I.Src].ValueKind == Kind::Constant) {
        Dest->Bias += Delta * uint32_t(Reg ? M[I.Src].Value : I.Immediate);
        return;
      }
      if (Views[I.Src].Origin == Dest->Stride && !Views[I.Src].Offset) {
        Dest->Multiple += Delta;
        return;
      }
    }
    Dest.reset();
  }

  // A second test can bound the next element before checking it
  // against a remainder. Keep the adjacent guard too.
  void rememberWord(unsigned Reg, const Range &Allowed, size_t Step) {
    if (!Scaled)
      return;
    const auto &V = Scaled->Registers[Reg];
    if (!V || !V->Base || V->High)
      return;
    auto Low = Allowed.truncate(kWordBitWidth);
    if (Low.isFullSet())
      return;
    // For repeated bounds on adjacent elements, prefer the first
    // available arm when looking for another path. Only the actual
    // value and its own range participate in contradiction checking.
    const auto &Last = Scaled->Last;
    if (Last && Last->Value.Stride == V->Stride &&
        Last->Value.Bias == V->Bias && Last->Allowed == Low &&
        (Last->Value.Multiple + 1 == V->Multiple ||
         Last->Value.Multiple == V->Multiple + 1))
      Step = Last->Step;
    Scaled->Previous = std::move(Scaled->Last);
    Scaled->Last = WordGuard{*V, std::move(Low), Step};
  }

  bool compatibleWords(unsigned A, unsigned B) {
    auto X = Scaled->Registers[A], Y = Scaled->Registers[B];
    if (!X || !Y || X->High || Y->High || X->Stride != Y->Stride)
      return true;
    if (!X->Base)
      std::swap(X, Y);
    if (!X->Base || Y->Base)
      return true;
    for (const auto *Bound : {&Scaled->Last, &Scaled->Previous}) {
      if (!*Bound)
        continue;
      const auto &G = **Bound;
      const auto &V = G.Value;
      // X==Y implies V == V-X+Y. Only use this identity when the
      // unknown product and every occurrence of the stride cancel.
      if (V.Base != X->Base || V.Stride != X->Stride ||
          V.Multiple + Y->Multiple != X->Multiple)
        continue;
      const uint32_t Start = V.Bias - X->Bias + Y->Bias;
      const uint32_t End = Start + Y->Maximum + 1;
      Range Implied(llvm::APInt(kWordBitWidth, Start),
                    llvm::APInt(kWordBitWidth, End));
      if (G.Allowed.intersectWith(Implied).isEmptySet()) {
        Bypass = G.Step;
        return false;
      }
    }
    return true;
  }

  View &view(unsigned Reg) {
    View &V = Views[Reg];
    if (!V.Origin)
      V.Origin = Next++;
    return V;
  }

  static llvm::APInt bits(uint64_t Value) {
    return llvm::APInt(kDoubleWordBitWidth, Value);
  }

  template <typename Fn> void update(size_t Origin, Fn F) {
    auto Apply = [&](View &V) {
      if (V.Origin == Origin)
        F(V);
    };
    llvm::for_each(Views, Apply);
    if (LastSpill)
      Apply(LastSpill->Value);
    if (Field)
      Apply(Field->Scalar);
    for (auto &Frame : Callers)
      llvm::for_each(Frame, Apply);
    for (auto &Load : Loads)
      Apply(Load.second);
  }

  static Range domain(const View &V) {
    return V.Domain ? V.Domain->subtract(bits(-V.Offset))
                    : Range::getFull(kDoubleWordBitWidth);
  }

  bool constrain(unsigned Reg, Range Allowed, size_t Step) {
    const View &V = view(Reg);
    Allowed = Allowed.subtract(bits(V.Offset));
    if (V.Domain)
      Allowed = Allowed.intersectWith(*V.Domain);
    if (Allowed.isEmptySet()) {
      if (V.RestrictedAt && *V.RestrictedAt < Step)
        Reconsider = V.RestrictedAt;
      return false;
    }
    if (V.Domain == Allowed || Allowed.isFullSet())
      return true;
    update(V.Origin, [&](View &Other) {
      Other.Domain = Allowed;
      Other.RestrictedAt = Step;
    });
    return true;
  }

  bool join(unsigned Left, unsigned Right, size_t Step) {
    const View &A = view(Left);
    const View B = view(Right);
    if (B.Domain && !constrain(Left, domain(B), Step))
      return false;
    update(B.Origin, [&](View &V) {
      V.Origin = A.Origin;
      V.Offset += A.Offset - B.Offset;
      V.Domain = A.Domain;
      V.RestrictedAt = A.RestrictedAt;
    });
    return true;
  }

  // Project the comparison on each operand. Intervals alone cannot
  // distinguish x < y followed by y <= x when both are unknown.
  bool relate(unsigned Left, unsigned Right, Cmp::Predicate Pred, size_t Step) {
    const View &A = Views[Left], &B = Views[Right];
    const auto Swapped = Cmp::getSwappedPredicate(Pred);
    if (Previous && (Previous->contradicts(A, B, Pred) ||
                     Previous->contradicts(B, A, Swapped))) {
      Reconsider = Previous->Step;
      return false;
    }
    if (Pred == Cmp::ICMP_EQ)
      return join(Left, Right, Step);
    Previous = Comparison{A.Origin, B.Origin, A.Offset, B.Offset, Pred, Step};
    return constrain(Left, Range::makeAllowedICmpRegion(Pred, domain(B)),
                     Step) &&
           constrain(Right, Range::makeAllowedICmpRegion(Swapped, domain(A)),
                     Step);
  }

public:
  PathConditions(size_t PrivateBytes, callx::RouteFacts::JoinedGuard *Probe)
      : Probe(Probe), PrivateBytes(PrivateBytes) {}

  std::optional<size_t> Reconsider;
  std::optional<size_t> Bypass;

  // Save the identities, not a snapshot of what we knew at entry. A
  // guard in the guest can constrain a saved value before replacing it.
  void enter() {
    auto &Caller = Callers.emplace_back();
    for (unsigned R = 0; R < Caller.size(); ++R)
      Caller[R] = view(kFirstCalleeSavedRegister + R);
    forget(kReturnRegister);
    forget(kFramePointerRegister);
  }

  void leave() {
    if (Field && !Field->Bytes)
      forgetField();
    Views = {};
    llvm::copy(Callers.pop_back_val(),
               Views.begin() + kFirstCalleeSavedRegister);
  }

  void forgetField() { Field.reset(); }

  void observeStore(const MedInstruction &I, const MachineState &M,
                    size_t Step) {
    if (!Probe)
      return;
    const auto A = memoryAddress(M[I.Dst], I.Offset);
    const unsigned Bytes = I.Semantics.MemoryWidth / kBitsPerByte;
    // Before the guard, keep a saved unknown across disjoint stores only
    // when their complete addresses use the same frame coordinates.
    const bool Frame = A && A->ValueKind == Kind::StackAddress;
    auto overlaps = [&](const RegisterValue &Word) {
      return A->Value < Word.Value ? Word.Value - A->Value < Bytes
                                   : A->Value - Word.Value < sizeof(uint64_t);
    };
    if (LastSpill && (!Frame || overlaps(LastSpill->Address)))
      LastSpill.reset();
    // After binding, ordinary replay invalidates the concrete scratch
    // word on any may-alias write. An exact rewrite, even with the same
    // contents, must not establish provenance for the later reload.
    if (Probe->Word && (!A || (Frame && overlaps(*Probe->Word))))
      Probe->Word.reset();
    if (Step >= Probe->GuardStep || !Frame || !Callers.empty() ||
        I.Form != OperandForm::StoreReg || Bytes != sizeof(uint64_t) ||
        M[I.Src].ValueKind != Kind::Unknown || A->Value < kStackStart ||
        PrivateBytes < Bytes || A->Value - kStackStart > PrivateBytes - Bytes ||
        !view(I.Src).sameValue(view(Probe->Register)))
      return;
    LastSpill = Spill{*A, view(I.Src)};
  }

  void store(const MedInstruction &I, const MachineState &Before, size_t Step) {
    Loads.clear();
    observeStore(I, Before, Step);
    if (!Field)
      return;
    auto A = memoryAddress(Before[I.Dst], I.Offset);
    const unsigned Bytes = I.Semantics.MemoryWidth / kBitsPerByte;
    // Graph::initial uses the first automatic frame as the origin.
    // Do not retain a spill from a frame that can return and be reused.
    if (!A || A->ValueKind != Kind::StackAddress || A->Value < kStackStart ||
        Bytes > PrivateBytes || A->Value - kStackStart > PrivateBytes - Bytes) {
      forgetField();
      return;
    }
    auto &F = *Field;
    if (I.Form == OperandForm::StoreReg && Views[I.Src].sameValue(F.Scalar) &&
        I.Semantics.MemoryWidth >= F.Width) {
      F.Spill = A->Value;
      F.Bytes = Bytes;
    } else if (F.Bytes && A->Value < F.Spill + F.Bytes &&
               F.Spill < A->Value + Bytes) {
      F.Bytes = 0;
    }
  }

  // Only the qualification query's private-frame premise separates
  // incoming data from the validator's writes to local result storage.
  // The ordinary path API must not make this assumption.
  bool fieldLoad(const MedInstruction &I, const MachineState &Before) {
    const unsigned Width = I.Semantics.MemoryWidth;
    const auto &Base = Before[I.Src];
    if (Base.ValueKind == Kind::StackAddress) {
      if (!Field || Width != Field->Bytes * kBitsPerByte)
        return false;
      auto A = memoryAddress(Base, I.Offset);
      if (!A || A->Value != Field->Spill)
        return false;
    } else {
      if (Base.ValueKind != Kind::Unknown || Width >= kDoubleWordBitWidth)
        return false;
      const auto &B = view(I.Src);
      const uint64_t Offset = B.Offset + I.Offset;
      if (!Field) {
        // The input has to survive this call in a saved register. A
        // displacement on either copy belongs to the field's address.
        if (Callers.size() != 1 ||
            !llvm::any_of(Callers.front(),
                          [&](const View &V) { return V.Origin == B.Origin; }))
          return false;
        View V;
        V.Origin = Next++;
        Field = CheckedField{B.Origin, Offset, Width, V};
      } else if (!Field->Bytes || Field->Base != B.Origin ||
                 Field->Offset != Offset || Field->Width != Width)
        return false;
    }
    Views[I.Dst] = Field->Scalar;
    return true;
  }

  void forgetLoads() {
    Loads.clear();
    LastSpill.reset();
    Scaled.reset();
  }
  void forget(unsigned Reg) { Views[Reg] = {}; }

  std::optional<bool> reflexiveResult(const MedInstruction &I) const {
    const View &A = Views[I.Dst];
    if (I.Semantics.Source != OperandSourceKind::SourceRegister ||
        !A.sameValue(Views[I.Src]))
      return I.reflexiveComparisonResult();
    MedInstruction Same = I;
    Same.Src = Same.Dst;
    return Same.reflexiveComparisonResult();
  }

  bool assume(const MedInstruction &I, MachineState &State, RegisterValue Right,
              bool Taken, size_t Step) {
    auto Pred = predicate(I.Op);
    if (Pred == Cmp::BAD_ICMP_PREDICATE)
      return true; // JSET is not an integer relation.
    if (!Taken)
      Pred = Cmp::getInversePredicate(Pred);
    RegisterValue Left = State[I.Dst];
    unsigned Reg = I.Dst;
    if (Left.ValueKind == Kind::Constant) {
      Reg = I.Src;
      std::swap(Left, Right);
      Pred = Cmp::getSwappedPredicate(Pred);
    }
    if (Right.ValueKind == Kind::Constant) {
      const auto Allowed = Range::makeExactICmpRegion(Pred, bits(Right.Value));
      rememberWord(Reg, Allowed, Step);
      if (!constrain(Reg, Allowed, Step))
        return false;
      // Only an explicit full-width equality supplies an exact value.
      if (Pred == Cmp::ICMP_EQ && Left.ValueKind == Kind::Unknown) {
        const View &A = Views[Reg];
        if (Probe && Step == Probe->GuardStep && LastSpill &&
            LastSpill->Value.sameValue(A)) {
          State.Scratch.Values.writeValues(LastSpill->Address, Right);
          Probe->Word = LastSpill->Address;
        }
        for (unsigned R = 0; R < kRegisterCount; ++R) {
          if (!A.Offset && !Right.Value && Views[R].ZeroIf == A.Origin &&
              !constrain(R, Range(bits(0)), Step))
            return false;
          if (Views[R].sameValue(A) && State[R].ValueKind == Kind::Unknown)
            State.Registers[R] = Right;
        }
      }
      return true;
    }
    if (Scaled && Pred == Cmp::ICMP_EQ && !compatibleWords(I.Dst, I.Src))
      return false;
    const View &A = view(I.Dst);
    const View &B = view(I.Src);
    if (A.Origin != B.Origin)
      return Left.ValueKind != Kind::Unknown ||
             Right.ValueKind != Kind::Unknown ||
             relate(I.Dst, I.Src, Pred, Step);

    // With a nonzero displacement, (x + d) < x iff the addition wraps.
    // Signed order is unsigned order after toggling the sign bit.
    uint64_t Delta = A.Offset - B.Offset;
    if (Cmp::isEquality(Pred))
      return (Pred == Cmp::ICMP_EQ) == (Delta == 0);
    if (!Delta)
      return evaluateBranchCondition(I.Op, I.Width, 0, 0) == Taken;
    const bool Less = Pred == Cmp::ICMP_ULT || Pred == Cmp::ICMP_ULE ||
                      Pred == Cmp::ICMP_SLT || Pred == Cmp::ICMP_SLE;
    Range Allowed = Range::makeExactICmpRegion(
        Less ? Cmp::ICMP_UGE : Cmp::ICMP_ULT, bits(-Delta));
    if (Cmp::isSigned(Pred))
      Allowed =
          Allowed.subtract(bits(uint64_t{1} << (kDoubleWordBitWidth - 1)));
    return constrain(I.Src, Allowed, Step);
  }

  void transfer(const MedInstruction &I, const MachineState &Before) {
    if (!I.Semantics.WritesDestination)
      return;
    transferWord(I, Before);
    if (I.Dst == kFramePointerRegister) {
      forgetLoads();
      forgetField();
    } else if (PrivateBytes && I.Op == Operation::Load && fieldLoad(I, Before))
      return;
    if (I.Op == Operation::Load && I.Src == kFramePointerRegister &&
        I.Dst != kFramePointerRegister &&
        I.Semantics.MemoryWidth == kDoubleWordBitWidth) {
      // Applying a guard visits every remembered alias. Use the ordinary
      // scratch byte budget for reload identities, independently of the
      // much larger route table of words with proven contents.
      if (Loads.size() >= kMaxModeledScratchBytes / sizeof(uint64_t) &&
          !Loads.contains(I.Offset)) {
        forget(I.Dst);
        return;
      }
      auto &Old = Loads[I.Offset];
      if (!Old.Origin)
        Old.Origin = Next++;
      Views[I.Dst] = Old;
      return;
    }
    if (I.Width == kDoubleWordBitWidth) {
      const bool FromReg =
          I.Semantics.Source == OperandSourceKind::SourceRegister;
      if (FromReg && I.Op == Operation::Mov) {
        Views[I.Dst] = view(I.Src);
        return;
      }
      if (FromReg && I.Op == Operation::Add &&
          Before[I.Dst].ValueKind == Kind::Constant &&
          Before[I.Src].ValueKind == Kind::Unknown) {
        auto V = view(I.Src);
        V.Offset += Before[I.Dst].Value;
        V.ZeroIf = 0;
        Views[I.Dst] = V;
        return;
      }
      if (I.Op == Operation::Or && FromReg) {
        const View &A = view(I.Dst);
        const View &B = view(I.Src);
        const size_t Result = Next++;
        for (auto &V : Views)
          if (V.sameValue(A) || V.sameValue(B))
            V.ZeroIf = Result;
        forget(I.Dst);
        Views[I.Dst].Origin = Result;
        return;
      }
      if (!FromReg || Before[I.Src].ValueKind == Kind::Constant) {
        const uint64_t Amount =
            FromReg ? Before[I.Src].Value
                    : normalizeImmediate(I.Immediate, I.Semantics.Immediate);
        if (I.Op == Operation::Add ||
            (I.Op == Operation::Sub && !I.Semantics.SwapOperands)) {
          auto &V = view(I.Dst);
          V.Offset += I.Op == Operation::Add ? Amount : -Amount;
          V.ZeroIf = 0;
          return;
        }
        // Loads zero-extend. A mask that keeps every bit of the
        // original field cannot change its value, even after widening.
        if (I.Op == Operation::And && Field &&
            Views[I.Dst].sameValue(Field->Scalar) &&
            ((~Amount) & ((uint64_t{1} << Field->Width) - 1)) == 0)
          return;
        if (I.Op == Operation::RSh) {
          // A logical shift cannot leave any high bits set. A zero
          // shift preserves the original identity and all its guards.
          const auto Upper =
              *evaluateScalarALU(I.Op, I.Width, UINT64_MAX, Amount);
          if (Upper != UINT64_MAX) {
            forget(I.Dst);
            view(I.Dst).Domain =
                Range::makeExactICmpRegion(Cmp::ICMP_ULE, bits(Upper));
          }
          return;
        }
      }
    }
    forget(I.Dst);
  }
};

/// Route frames a value may address under frame discipline: bit D is the
/// frame of the route's D-th active guest call, the first listed slot's frame
/// being bit 0.
using FrameMask = uint64_t;

/// Frame-discipline bookkeeping for one route replay.
///
/// The premise is that a pointer derived from a frame by arithmetic stays
/// inside that frame and that no code names a stack address by constant. A
/// callee the route passes over, and a store through an address the route does
/// not determine, can then reach a route frame only through a pointer into it
/// that left the frame: one stored outside it, or live in r0-r9 at a call the
/// route passes over. Such a frame is exposed for the rest of the route; the
/// others keep their typed facts across the call or store.
class FrameDiscipline {
public:
  FrameDiscipline(const SBFProgram &Program, const MachineState &State)
      : Size(Program.Config.StackFrameSize) {
    Tops.push_back(State[kFramePointerRegister]);
  }

  /// Whether every active route frame has a known frame-relative extent.
  bool usable() const {
    return llvm::all_of(Tops, [](const RegisterValue &Top) {
      return Top.ValueKind == RegisterValue::Kind::StackAddress;
    });
  }

  FrameMask of(const MachineState &State, unsigned Register) const {
    return Masks[Register] | derived(State[Register]);
  }

  /// The route enters a guest: its frame becomes the next bit. A callee sees
  /// the argument registers; r6-r9 and r10 are restored on its return.
  void enter(const MachineState &State) {
    Saved.push_back({Masks[6], Masks[7], Masks[8], Masks[9]});
    Tops.push_back(State[kFramePointerRegister]);
    Masks[kReturnRegister] = 0;
  }

  void leave() {
    Tops.pop_back();
    const auto Restored = Saved.pop_back_val();
    std::copy(Restored.begin(), Restored.end(), Masks.begin() + 6);
  }

  /// Apply the provenance transfer of one non-call instruction. \p Before is
  /// the state the instruction reads; the shared transfer runs separately.
  void transfer(const MedInstruction &I, const MachineState &Before) {
    if (I.Op == Operation::Store) {
      const FrameMask Value =
          I.Semantics.Source == OperandSourceKind::SourceRegister
              ? of(Before, I.Src)
              : 0;
      const auto Address = memoryAddress(Before[I.Dst], I.Offset);
      if (!Address || Address->ValueKind != RegisterValue::Kind::StackAddress) {
        Exposed |= Value;
        return;
      }
      const FrameMask Home = derived(*Address);
      Exposed |= Value & ~Home;
      const unsigned Width = I.Width / kBitsPerByte;
      const va_t Word = Address->Value & ~va_t{7};
      if (Width == sizeof(uint64_t) && Address->Value == Word) {
        if (Value)
          Stored[Word] = Value;
        else
          Stored.erase(Word);
      } else if (Value) {
        Stored[Word] |= Value;
        Stored[(Address->Value + Width - 1) & ~va_t{7}] |= Value;
      }
      return;
    }
    if (I.Op == Operation::Load) {
      FrameMask Loaded = 0;
      const auto Address = memoryAddress(Before[I.Src], I.Offset);
      if (Address && Address->ValueKind == RegisterValue::Kind::StackAddress) {
        const unsigned Width = I.Semantics.MemoryWidth / kBitsPerByte;
        for (va_t Word = Address->Value & ~va_t{7};
             Word < Address->Value + Width; Word += 8)
          if (auto It = Stored.find(Word); It != Stored.end())
            Loaded |= It->second;
      } else if (const FrameMask Base = of(Before, I.Src)) {
        // An undetermined offset into these frames may read any word there.
        for (const auto &[Word, Mask] : Stored)
          if (derived({RegisterValue::Kind::StackAddress, Word, 0}) & Base)
            Loaded |= Mask;
      }
      Masks[I.Dst] = Loaded;
      return;
    }
    if (I.Op == Operation::Mov) {
      Masks[I.Dst] = I.Semantics.Source == OperandSourceKind::SourceRegister
                         ? of(Before, I.Src)
                         : 0;
      return;
    }
    if (I.Semantics.Terminator != TerminatorKind::None)
      return;
    if (I.Op == Operation::LoadImm) {
      Masks[I.Dst] = 0;
      return;
    }
    // Arithmetic keeps every frame either operand may address, including
    // 32-bit halves that a later combination can reassemble.
    if (I.Semantics.WritesDestination)
      Masks[I.Dst] = of(Before, I.Dst) |
                     (I.Semantics.Source == OperandSourceKind::SourceRegister
                          ? of(Before, I.Src)
                          : 0);
  }

  /// A store through an undetermined address: a frame-derived base stays in
  /// its frames; any other base reaches only exposed frames and the heap.
  void forgetStore(const MedInstruction &I, MachineState &State) {
    if (I.Semantics.Source == OperandSourceKind::SourceRegister)
      Exposed |= of(State, I.Src);
    if (const FrameMask Base = of(State, I.Dst)) {
      State.Scratch.Memory.clear();
      for (unsigned D = 0; D < Tops.size(); ++D)
        if (Base & (FrameMask{1} << D))
          State.Scratch.Values.invalidate(
              RegisterValue{RegisterValue::Kind::StackAddress, low(D), 0},
              Size);
      return;
    }
    keepUnexposed(State);
  }

  /// A guest call the route passes over. Everything it is handed is exposed.
  void forgetCall(MachineState &State) {
    for (unsigned Register = 0; Register < kFramePointerRegister; ++Register)
      Exposed |= of(State, Register);
    keepUnexposed(State);
    for (unsigned Register = 0; Register <= kArgumentRegisters.back();
         ++Register)
      Masks[Register] = 0;
  }

  /// A host call writes only its argument windows (applied by the shared
  /// transfer), but one that reads and writes memory can copy a stored frame
  /// pointer anywhere. A cross-program invocation runs in another VM.
  void hostCall(const MedInstruction &I) {
    if (!I.Syscall ||
        (hasEffect(I.Syscall->Effects, SyscallEffect::ReadsMemory) &&
         hasEffect(I.Syscall->Effects, SyscallEffect::WritesMemory) &&
         !hasEffect(I.Syscall->Effects, SyscallEffect::CPI)))
      for (const auto &[Word, Mask] : Stored)
        Exposed |= Mask;
    for (unsigned Register = 0; Register <= kArgumentRegisters.back();
         ++Register)
      Masks[Register] = 0;
  }

private:
  uint64_t Size;
  llvm::SmallVector<RegisterValue, 8> Tops;
  llvm::SmallVector<std::array<FrameMask, 4>, 8> Saved;
  std::array<FrameMask, kRegisterCount> Masks{};
  std::map<va_t, FrameMask> Stored;
  FrameMask Exposed = 0;

  va_t top(unsigned D) const {
    return Tops[D].Value + static_cast<uint64_t>(Tops[D].Offset);
  }
  va_t low(unsigned D) const { return top(D) - Size; }

  FrameMask derived(const RegisterValue &Value) const {
    if (Value.ValueKind != RegisterValue::Kind::StackAddress)
      return 0;
    const va_t Address = Value.Value + static_cast<uint64_t>(Value.Offset);
    FrameMask Mask = 0;
    for (unsigned D = 0; D < Tops.size(); ++D)
      if (low(D) <= Address && Address <= top(D))
        Mask |= FrameMask{1} << D;
    return Mask;
  }

  void keepUnexposed(MachineState &State) {
    const StoredRegisterMemory Before = State.Scratch.Values;
    State.Scratch.Values.clear();
    State.Scratch.Memory.clear();
    State.Scratch.Values.includeCells(Before, [&](const RegisterValue &Cell) {
      if (Cell.ValueKind != RegisterValue::Kind::StackAddress)
        return false;
      for (unsigned D = 0; D < Tops.size(); ++D)
        if (!(Exposed & (FrameMask{1} << D)) && low(D) <= Cell.Value &&
            Cell.Value < top(D))
          return true;
      return false;
    });
  }
};

llvm::Expected<std::optional<size_t>>
replayPath(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots,
           MachineState &State, bool AcrossCalls,
           std::optional<size_t> AssumedCallbackStep,
           bool AssumeFrameDiscipline = false,
           callx::RouteFacts *Conditions = nullptr) {
  if (AssumedCallbackStep &&
      (Slots.empty() || *AssumedCallbackStep >= Slots.size() - 1))
    return llvm::createStringError(
        "callback step must precede the final CALLX");
  auto *Probe = Conditions && Conditions->Guard ? &*Conditions->Guard : nullptr;
  PathConditions Predicates(
      Conditions ? callx::privateFrameSize(Conditions->G) : 0, Probe);
  std::optional<FrameDiscipline> Frames;
  if (AssumeFrameDiscipline) {
    // The premise is checked on traces of programs whose automatic frames
    // are separated by unmapped gaps; contiguous or manual frames place a
    // neighbour's frame within reach of a small displacement.
    if (AssumedCallbackStep ||
        !versionHasFeature(Program.Low.TheVersion,
                           VersionFeature::StackFrameGaps) ||
        versionHasFeature(Program.Low.TheVersion,
                          VersionFeature::ManualStackFrames) ||
        Program.Config.MaxCallDepth > 64)
      return llvm::createStringError(
          "frame discipline requires gapped "
          "automatic frames and no assumed callback");
    Frames.emplace(Program, State);
    if (!Frames->usable())
      return llvm::createStringError(
          "frame discipline requires a frame-relative frame pointer");
  }
  struct Caller {
    size_t ReturnSlot;
    std::array<RegisterValue, kCalleeSavedRegisterCount + 1> Saved;
  };
  llvm::SmallVector<Caller, 4> Callers;
  auto ForgetFrame = [&] {
    const uint64_t Size = Program.Config.StackFrameSize;
    const auto Base = memoryAddress(State[kFramePointerRegister],
                                    -static_cast<int64_t>(Size));
    if (!Base || versionHasFeature(Program.Low.TheVersion,
                                   VersionFeature::ManualStackFrames)) {
      State.Scratch.clear();
      return;
    }
    State.Scratch.Memory.clear();
    State.Scratch.Values.invalidate(*Base, Size);
  };
  // The multi-route query already has a bounded index. Ordinary path
  // clients still need no image-sized allocation for a short route.
  auto instruction = [&](size_t Slot) -> const MedInstruction * {
    if (Conditions)
      return Conditions->instruction(Slot);
    const auto &Instructions = Program.Med.Instructions;
    auto It = llvm::lower_bound(Instructions, Slot,
                                [](const MedInstruction &I, size_t Position) {
                                  return I.Slot < Position;
                                });
    return It != Instructions.end() && It->Slot == Slot ? &*It : nullptr;
  };
  for (size_t Step = 0; Step < Slots.size(); ++Step) {
    const size_t Slot = Slots[Step];
    const auto *It = instruction(Slot);
    if (!It || Program.Low.Instructions[Slot].isInvalid())
      return llvm::createStringError(
          "invalid instruction in CALLX path at step %zu", Step);
    const bool AssumeEntry = AssumedCallbackStep == Step;
    if (AssumeEntry &&
        (Slot == Slots.back() || It->Op != Operation::CallX ||
         It->Call != CallKind::Indirect ||
         State[It->CallRegister].ValueKind != RegisterValue::Kind::Unknown ||
         Slots[Step + 1] == Slot + It->SlotWidth))
      return llvm::createStringError(
          "expected a distinct unresolved guest CALLX at callback step %zu",
          Step);
    if (Step + 1 == Slots.size()) {
      if (It->Op != Operation::CallX)
        return llvm::createStringError(
            "CALLX path must end at a CALLX instruction");
      const auto &Value = State[It->CallRegister];
      if (Value.ValueKind != RegisterValue::Kind::Constant)
        return std::optional<size_t>{};
      return rawCallXTargetSlot(Value.Value, Program.Low.TextAddress,
                                Program.Low.Instructions.size());
    }
    if (!AcrossCalls &&
        (It->Call != CallKind::None || It->Op == Operation::Exit))
      return llvm::createStringError("intermediate call or return at slot %zu",
                                     Slot);

    const size_t Next = Slots[Step + 1];
    const size_t Fallthrough = Slot + It->SlotWidth;
    if (It->Call != CallKind::None || It->Op == Operation::Exit) {
      Predicates.forgetLoads();
      if (Conditions)
        Conditions->boundary();
    }
    if (It->Op == Operation::Exit) {
      if (Callers.empty() || Callers.back().ReturnSlot != Next)
        return llvm::createStringError("unmatched return at slot %zu", Slot);
      // Restored registers name caller values, not their callee copies.
      Predicates.leave();
      ForgetFrame();
      llvm::copy(Callers.back().Saved,
                 State.Registers.begin() + kFirstCalleeSavedRegister);
      Callers.pop_back();
      if (Frames)
        Frames->leave();
      continue;
    }
    if (It->Call != CallKind::None) {
      if (Conditions &&
          !Conditions->permitsCall(*It, State, Next == Fallthrough))
        return llvm::createStringError(
            "impossible CALLX route transition at slot %zu", Slot);
      std::optional<size_t> Target = It->CallTarget;
      if (AssumeEntry) {
        // The next iteration validates the instruction boundary. Even on
        // this edge the callee register need not be an exact entry address.
        Target = Next;
      } else if (It->Op == Operation::CallX) {
        const auto &Callee = State[It->CallRegister];
        Target = Callee.ValueKind == RegisterValue::Kind::Constant
                     ? rawCallXTargetSlot(Callee.Value, Program.Low.TextAddress,
                                          Program.Low.Instructions.size())
                     : std::nullopt;
      }
      if (Next == Fallthrough) {
        if (Probe && Probe->Word && Step < Probe->ReadStep) {
          Probe->OpaqueStep = Step;
          Probe->Word.reset();
        }
        Predicates.forgetField();
        if (Conditions)
          Conditions->skip(Step, *It, Target, State);
        if (Target == Fallthrough)
          return llvm::createStringError("ambiguous call edge at slot %zu",
                                         Slot);
        if (It->Call != CallKind::Internal && It->Call != CallKind::Indirect &&
            It->Call != CallKind::Syscall)
          return llvm::createStringError("unresolved call at slot %zu", Slot);
        for (unsigned R = 0; R < callClobberedRegisterCount(It->Call); ++R)
          Predicates.forget(R);
        // The contract supplies a normal return. The shared transfer applies
        // the appropriate clobbers and retains only certified scratch facts.
        // Under frame discipline a passed-over guest keeps unexposed frames.
        if (Conditions && It->Call != CallKind::Syscall &&
            Conditions->preserve(*It, State, Slots.drop_front(Step + 1))) {
          applyRegisterTransfer(*It, State.Registers, Program.ExecutableImage,
                                &State.Scratch.Values);
        } else if (Frames && It->Call != CallKind::Syscall) {
          Frames->forgetCall(State);
          applyRegisterTransfer(*It, State.Registers, Program.ExecutableImage,
                                &State.Scratch.Values);
        } else {
          if (Frames)
            Frames->hostCall(*It);
          applyTransfer(*It, State, Program.ExecutableImage,
                        ScratchLoadPolicy::ProvenValues);
        }
      } else {
        if (!Target || Next != *Target ||
            (It->Call != CallKind::Internal && It->Call != CallKind::Indirect))
          return llvm::createStringError("unproven call edge at slot %zu",
                                         Slot);
        if (Callers.size() + 1 >= Program.Config.MaxCallDepth)
          return llvm::createStringError(
              "route exceeds the VM call depth at slot %zu", Slot);
        Caller &Frame = Callers.emplace_back();
        Predicates.enter();
        Frame.ReturnSlot = Fallthrough;
        std::copy(State.Registers.begin() + kFirstCalleeSavedRegister,
                  State.Registers.end(), Frame.Saved.begin());
        // Legacy dispatch may perform a host operation before guest entry.
        if (It->Dispatch == CallDispatchPolicy::LegacyRuntimeThenFunction &&
            Program.isSyscallRegistered(static_cast<uint32_t>(It->Immediate))) {
          State = {};
          Predicates.forgetField();
          for (unsigned R = 0; R < kRegisterCount; ++R)
            Predicates.forget(R);
        }
        State.Registers[kReturnRegister] = {};
        pushAbstractFrame(State.Registers, Program);
        ForgetFrame();
        if (Frames) {
          Frames->enter(State);
          if (!Frames->usable())
            Frames.reset(); // A legacy host dispatch reset the frame pointer.
        }
      }
      continue;
    }
    bool Allowed = Next == Fallthrough;
    if (It->Op == Operation::Jump) {
      Allowed = It->BranchTarget == Next;
    } else if (It->Semantics.Terminator == TerminatorKind::ConditionalJump) {
      const auto &Left = State[It->Dst];
      const bool RegisterSource =
          It->Semantics.Source == OperandSourceKind::SourceRegister;
      const auto Right =
          RegisterSource
              ? State[It->Src]
              : RegisterValue{
                    RegisterValue::Kind::Constant,
                    normalizeImmediate(It->Immediate, It->Semantics.Immediate)};
      const auto Selected =
          Conditions ? Conditions->branch(*It, State) : std::nullopt;
      if (Conditions && !Selected && It->BranchTarget != Fallthrough)
        Conditions->Choices.push_back(Step);
      if (Selected)
        Allowed = *Selected ? It->BranchTarget == Next : Next == Fallthrough;
      else if (auto Reflexive = Predicates.reflexiveResult(*It))
        Allowed = *Reflexive ? It->BranchTarget == Next : Next == Fallthrough;
      else if (Left.ValueKind == RegisterValue::Kind::Constant &&
               Right.ValueKind == RegisterValue::Kind::Constant)
        Allowed =
            evaluateBranchCondition(It->Op, It->Width, Left.Value, Right.Value)
                ? It->BranchTarget == Next
                : Next == Fallthrough;
      else {
        Allowed |= It->BranchTarget == Next;
        // The slot sequence distinguishes the comparison outcomes only
        // when the two edges have different destinations. A 32-bit guard
        // cannot supply the high bits of a guest address.
        if (Allowed && It->Width == kDoubleWordBitWidth &&
            It->BranchTarget != Fallthrough &&
            !Predicates.assume(*It, State, Right, It->BranchTarget == Next,
                               Step)) {
          if (Conditions) {
            Conditions->Reconsider = Predicates.Reconsider;
            Conditions->Bypass = Predicates.Bypass;
          }
          Allowed = false;
        }
      }
    }
    if (!Allowed) {
      if (Conditions)
        Conditions->Conflict = Step;
      return llvm::createStringError(
          "inconsistent path successor after slot %zu", Slot);
    }
    if (Probe && Step == Probe->ReadStep && Probe->Word)
      Probe->Reloaded =
          Probe->Word == memoryAddress(State[It->Src], It->Offset) &&
          State.Scratch.Values.readValues(*Probe->Word).singleton().ValueKind ==
              Kind::Constant;
    if (It->Op == Operation::Store)
      Predicates.store(*It, State, Step);
    if (Frames) {
      Frames->transfer(*It, State);
      if (It->Op == Operation::Store &&
          !memoryAddress(State[It->Dst], It->Offset)) {
        Frames->forgetStore(*It, State);
        continue;
      }
    }
    Predicates.transfer(*It, State);
    if (Conditions)
      Conditions->transfer(*It, State);
    else if (AcrossCalls)
      applyTransfer(*It, State, Program.ExecutableImage,
                    ScratchLoadPolicy::ProvenValues);
    else
      applyRegisterTransfer(*It, State.Registers, Program.ExecutableImage);
  }
  return llvm::createStringError("empty CALLX path");
}
} // namespace

llvm::Expected<std::optional<size_t>>
callx::verifyRoute(const SBFProgram &P, llvm::ArrayRef<unsigned> Route,
                   MachineState &State, callx::RouteFacts &Facts) {
  const ScopedRouteScratchCells Cells(kCallXRouteModeledScratchCells);
  return replayPath(P, Route, State, true, std::nullopt, false, &Facts);
}

llvm::Expected<std::optional<size_t>>
proveCallXPath(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots) {
  MachineState State;
  return replayPath(Program, Slots, State, false, std::nullopt);
}

llvm::Expected<std::optional<size_t>>
proveCallXRoute(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots,
                const MachineState *Initial,
                std::optional<size_t> AssumedCallbackStep,
                bool AssumeFrameDiscipline) {
  if (AssumeFrameDiscipline && Initial)
    return llvm::createStringError(
        "frame discipline does not combine with a trace origin");
  MachineState State;
  if (Initial)
    State = *Initial;
  const auto Limit =
      frameTranslationLimit(Program.Low.TheVersion, Program.Config);
  State.Scratch.Values.setFrameTranslationLimit(Limit);
  if (Limit &&
      State[kFramePointerRegister].ValueKind == RegisterValue::Kind::Unknown)
    State.Registers[kFramePointerRegister] =
        programEntryRegisterFacts(Program)[kFramePointerRegister];
  const ScopedRouteScratchCells Cells(kCallXRouteModeledScratchCells);
  return replayPath(Program, Slots, State, true, AssumedCallbackStep,
                    AssumeFrameDiscipline);
}
} // namespace neverd::sbf
