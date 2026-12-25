//===- SBFCallXReserve.cpp - Private table reserve guards ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Prove that every incoming growth test contradicts the small-reserve
/// branch under the insert-only table invariant.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXQualificationDetail.h"

#include "llvm/ADT/STLExtras.h"

#include <array>
#include <optional>

namespace neverd::sbf::callx {
namespace {

// The four words of an insert-only RawTable header are data, bucket mask,
// growth remaining and item count. The typed premise is G + I >= capacity,
// as a mathematical sum. It does not require G + I == capacity. Insertion
// subtracts at most one from G while incrementing I. A fresh or resized
// table starts with G = capacity - I.
constexpr int kMask = sizeof(uint64_t);
constexpr int kGrowth = 2 * kMask;
constexpr int kItems = 3 * kMask;

struct Name {
  size_t Definition;
  int64_t Offset = 0;
  bool operator==(const Name &) const = default;
};

/// Check the additional-count precondition at the call, not at the start
/// of the reserve routine. In particular the register holding the growth
/// word is often reused for the table argument.
static bool needsGrowth(const Graph &G, size_t Call) {
  const auto Prefix = G.prefix(Call, kCallXQualificationPrefix);
  auto M = G.initial();
  std::array<Name, kRegisterCount> Names{};
  for (unsigned R = 0; R < Names.size(); ++R)
    Names[R].Definition = R;
  struct Field {
    Name Base;
    Name Result;
  };
  llvm::SmallVector<Field, 4> Fields;
  struct Guard {
    Name Header;
    std::optional<Name> Additional;
  };
  llvm::SmallVector<Guard, 2> Guards;
  for (const auto [Index, S] : llvm::enumerate(Prefix)) {
    const auto &I = *G.Index.find(S);
    if (I.Call != CallKind::None || I.Op == Operation::Store) {
      Guards.clear();
      Fields.clear();
      for (unsigned R = 0; R < callClobberedRegisterCount(I.Call); ++R)
        Names[R] = {kRegisterCount + S * kRegisterCount + R};
    }
    if (I.Semantics.Terminator == TerminatorKind::ConditionalJump &&
        I.Width == kDoubleWordBitWidth && *I.BranchTarget != after(I)) {
      const size_t Next = Index + 1 == Prefix.size() ? Call : Prefix[Index + 1];
      const bool Taken = Next == *I.BranchTarget;
      for (const Field &F : Fields) {
        if (Names[I.Dst] != F.Result)
          continue;
        if (I.Form == OperandForm::BranchReg &&
            ((I.Op == Operation::UGe && !Taken) ||
             (I.Op == Operation::ULt && Taken)))
          Guards.push_back({F.Base, Names[I.Src]});
        if (I.Form == OperandForm::BranchImm && !I.Immediate &&
            ((I.Op == Operation::Ne && !Taken) ||
             (I.Op == Operation::Eq && Taken)))
          Guards.push_back({F.Base, std::nullopt});
      }
    }
    if (I.Semantics.WritesDestination) {
      Name Next{kRegisterCount + S * kRegisterCount + I.Dst};
      if (I.Width == kDoubleWordBitWidth) {
        if (I.Op == Operation::Mov && I.Form == OperandForm::DstSrc)
          Next = Names[I.Src];
        if (I.Op == Operation::Add && I.Form == OperandForm::DstImm) {
          Next = Names[I.Dst];
          Next.Offset += static_cast<int32_t>(I.Immediate);
        }
        if (I.Op == Operation::Load &&
            I.Semantics.MemoryWidth == kDoubleWordBitWidth) {
          auto Header = Names[I.Src];
          Header.Offset += I.Offset - kGrowth;
          Fields.push_back({Header, Next});
        }
      }
      Names[I.Dst] = Next;
    }
    applyTransfer(I, M, G.P.ExecutableImage, ScratchLoadPolicy::ProvenValues);
  }
  const bool Positive = M[2].ValueKind == Kind::Constant && M[2].Value != 0;
  if (Positive && M[1].ValueKind == Kind::StackAddress)
    if (const auto Key = memoryAddress(M[1], kGrowth))
      if (M.Scratch.Values.readValues(*Key).singleton() ==
          Value{Kind::Constant, 0})
        return true;
  return llvm::any_of(Guards, [&](const Guard &C) {
    return Names[1] == C.Header &&
           (C.Additional ? Names[2] == *C.Additional : Positive);
  });
}

enum class Term : uint8_t {
  Unknown,
  Header,
  Additional,
  Items,
  Total,
  Mask,
  Buckets,
  Eighth,
  Capacity,
  Half
};

struct Path {
  size_t PC;
  RegisterState R{};
  std::array<Term, kRegisterCount> T{};
  bool NoWrap = false;
  bool Small = false;
  bool Large = false;
  bool InPlace = false;
  size_t Length = 0;
};

/// Interpret just the operations forming the reserve inequality. Losing a
/// term is fine: no path reaching the call may depend on such a term.
static Term expression(const MedInstruction &I, const Path &S) {
  if (I.Width != kDoubleWordBitWidth)
    return Term::Unknown;
  const auto A = S.T[I.Dst], B = S.T[I.Src];
  if (I.Op == Operation::Mov && I.Form == OperandForm::DstSrc)
    return B;
  if (I.Op == Operation::Load && B == Term::Header &&
      I.Semantics.MemoryWidth == kDoubleWordBitWidth) {
    if (I.Offset == kItems)
      return Term::Items;
    if (I.Offset == kMask)
      return Term::Mask;
  }
  if (I.Op == Operation::Add && I.Form == OperandForm::DstSrc &&
      ((A == Term::Items && B == Term::Additional) ||
       (B == Term::Items && A == Term::Additional)))
    return Term::Total;
  if (I.Form != OperandForm::DstImm)
    return Term::Unknown;
  // capacity(mask) = mask for small tables and 7 * ((mask + 1) >> 3)
  // otherwise. Keep the two arms separate up to the capacity comparison.
  if (I.Op == Operation::Add && A == Term::Mask && S.Large && I.Immediate == 1)
    return Term::Buckets;
  if (I.Op == Operation::RSh && A == Term::Buckets && I.Immediate == 3)
    return Term::Eighth;
  if (I.Op == Operation::Mul && A == Term::Eighth && I.Immediate == 7)
    return Term::Capacity;
  if (I.Op == Operation::RSh && I.Immediate == 1 &&
      (A == Term::Capacity || (A == Term::Mask && S.Small)))
    return Term::Half;
  return Term::Unknown;
}

static bool reservePath(const Graph &G, size_t Call, Slots &Witness) {
  llvm::DenseSet<size_t> Live;
  Slots Entries;
  if (!G.cone(Call, Live, Entries, kCallXQualificationPrefix) ||
      Entries.size() != 1 || G.External[Entries.front()])
    return false;
  const size_t Entry = Entries.front();
  llvm::SmallVector<Path, 4> Work;
  Work.push_back({Entry});
  Work.back().T[1] = Term::Header;
  Work.back().T[2] = Term::Additional;
  size_t Visits = 0;
  bool Checked = false;
  while (!Work.empty()) {
    Path S = Work.pop_back_val();
    if (!Live.contains(S.PC))
      continue;
    if (!G.charge() || ++S.Length > Live.size() ||
        ++Visits > kCallXQualificationCone)
      return false;
    if (S.PC == Call) {
      if (!S.InPlace || !S.NoWrap)
        return false;
      Checked = true;
      continue;
    }
    const auto &I = *G.Index.find(S.PC);
    if (I.Call != CallKind::None ||
        (I.Op == Operation::Store && I.Dst != kFramePointerRegister))
      return false;
    if (I.Semantics.Terminator == TerminatorKind::ConditionalJump) {
      const auto A = S.R[I.Dst], B = operand(I, S.R);
      for (bool Taken : {false, true}) {
        if (A.ValueKind == Kind::Constant && B.ValueKind == Kind::Constant &&
            evaluateBranchCondition(I.Op, I.Width, A.Value, B.Value) != Taken)
          continue;
        Path Next = S;
        Next.PC = Taken ? *I.BranchTarget : after(I);
        if (I.Width == kDoubleWordBitWidth) {
          if (I.Form == OperandForm::BranchReg && S.T[I.Dst] == Term::Total) {
            if (S.T[I.Src] == Term::Items && I.Op == Operation::ULt && !Taken)
              Next.NoWrap = true;
            if (S.T[I.Src] == Term::Half && I.Op == Operation::UGt && !Taken)
              Next.InPlace = true;
          }
          if (I.Form == OperandForm::BranchImm && I.Op == Operation::ULt &&
              S.T[I.Dst] == Term::Mask && I.Immediate == 8) {
            Next.Small = Taken;
            Next.Large = !Taken;
          }
        }
        Work.push_back(Next);
      }
      continue;
    }
    if (I.Semantics.WritesDestination) {
      S.T[I.Dst] = expression(I, S);
      applyRegisterTransfer(I, S.R, G.P.ExecutableImage);
    }
    S.PC = I.BranchTarget.value_or(after(I));
    Work.push_back(S);
  }
  if (!Checked || G.callers(Entry).empty())
    return false;
  for (size_t Caller : G.callers(Entry)) {
    if (!needsGrowth(G, Caller))
      return false;
    Witness.push_back(Caller);
  }
  Witness.push_back(Call);
  return true;
}

} // namespace

void proveReserveGuards(Graph &G) {
  for (auto &Proof : G.Report.Sites) {
    if (Proof.Kind != CallXProofKind::Unresolved)
      continue;
    // A spill of the callback argument, not an arbitrary table method.
    const auto *Call = G.Index.find(Proof.Slot);
    if (!Call || G.Pred[Proof.Slot].size() != 1)
      continue;
    const auto &Load = *G.Index.find(G.Pred[Proof.Slot].front());
    if (Load.Op != Operation::Load || Load.Src != kFramePointerRegister ||
        Load.Dst != Call->CallRegister ||
        Load.Semantics.MemoryWidth != kDoubleWordBitWidth)
      continue;
    llvm::DenseSet<size_t> Live;
    Slots Entries, Witness;
    if (!G.cone(Proof.Slot, Live, Entries, kCallXQualificationCone) ||
        !llvm::all_of(Entries, [&](size_t Entry) {
          return !G.External[Entry] && !G.callers(Entry).empty() &&
                 llvm::all_of(G.callers(Entry), [&](size_t Caller) {
                   return reservePath(G, Caller, Witness);
                 });
        }))
      continue;
    // Additional > G and no carry imply I + Additional > capacity.
    // This contradicts the checked in-place condition <= capacity / 2.
    Proof.Kind = CallXProofKind::ReserveGuard;
    Proof.Witness.assign(Witness.begin(), Witness.end());
  }
}

} // namespace neverd::sbf::callx
