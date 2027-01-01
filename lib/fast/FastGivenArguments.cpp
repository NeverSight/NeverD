//===- FastGivenArguments.cpp - What calls show of parameters -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastGivenArguments.h"

#include "neverd/fast/Limits.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>

namespace neverd::fast {

namespace {

using Origin = GivenArgument::Origin;

/// The low bytes that hold a number, one or two, or zero where it takes more.
uint8_t bytesFor(uint64_t Number) {
  return Number <= UINT8_MAX ? 1 : Number <= UINT16_MAX ? 2 : 0;
}

/// The low bytes that hold a value, as GivenArgument has them, and how it
/// came to have no more.
struct Narrow {
  uint8_t Bytes = 0;
  Origin By = Origin::Any;
};

Narrow narrow(const ValueGraph &Values, Value V, unsigned Depth) {
  if (V == NoValue || Depth == limits::kMaxGivenValueDepth)
    return {};
  if (const std::optional<uint64_t> Bits = Values.asConstant(V))
    return {bytesFor(*Bits)};
  const ValueNode &N = Values.node(V);
  if (N.Kind == ValueKind::Load && N.Size <= 2)
    return {static_cast<uint8_t>(N.Size), Origin::Read};
  if (N.Kind != ValueKind::Operation)
    return {};
  if (Values.isTruth(V))
    return {1};
  // What two values make that is no wider than the wider of them.
  const auto Joined = [&](Value A, Value B) -> Narrow {
    const Narrow L = narrow(Values, A, Depth + 1);
    const Narrow R = L.Bytes ? narrow(Values, B, Depth + 1) : Narrow();
    if (!R.Bytes)
      return {};
    return {std::max(L.Bytes, R.Bytes), std::max(L.By, R.By)};
  };
  const std::optional<uint64_t> By =
      N.B != NoValue ? Values.asConstant(N.B) : std::nullopt;
  switch (N.Opcode) {
  case NdOp::INT_ZEXT: {
    const Narrow Of = narrow(Values, N.A, Depth + 1);
    const unsigned Size = Values.node(N.A).Size;
    if (Of.Bytes || Size > 2)
      return Of;
    // The low bytes of a register, or what an operation left in them.
    return {static_cast<uint8_t>(Size), Origin::Cut};
  }
  case NdOp::SUBBYTES:
    if (N.Size > 2)
      return {};
    return {static_cast<uint8_t>(N.Size), Origin::Cut};
  case NdOp::INT_AND: {
    // A mask of whole bytes cuts; another picks bits of whatever they are.
    Narrow Mask;
    if (By)
      Mask = {bytesFor(*By), *By == UINT8_MAX || *By == UINT16_MAX
                                 ? Origin::Cut
                                 : Origin::Any};
    const Narrow Of = narrow(Values, N.A, Depth + 1);
    if (!Of.Bytes || (Mask.Bytes && Mask.Bytes <= Of.Bytes))
      return Mask;
    return {Of.Bytes};
  }
  case NdOp::INT_RIGHT: {
    const unsigned Bits = N.Size * 8u;
    if (By && *By < Bits && Bits - *By <= 16)
      return {static_cast<uint8_t>(Bits - *By > 8 ? 2 : 1)};
    return {narrow(Values, N.A, Depth + 1).Bytes};
  }
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
    return Joined(N.A, N.B);
  case NdOp::SELECT:
    return Joined(N.B, N.C);
  default:
    return {};
  }
}

} // namespace

void describeGiven(const ValueGraph &Values, Value V, GivenArgument &Given) {
  const Narrow Of = narrow(Values, V, 0);
  Given.Bytes = Of.Bytes;
  Given.By = Of.By;
}

void sortGiven(llvm::SmallVectorImpl<GivenArgument> &Given) {
  llvm::sort(Given);
  size_t Kept = 0;
  for (const GivenArgument &G : Given)
    if (Kept < 2 || Given[Kept - 2] != G)
      Given[Kept++] = G;
  Given.truncate(Kept);
}

std::vector<GivenFacts>
settleGiven(size_t Count,
            llvm::function_ref<llvm::ArrayRef<GivenArgument>(size_t)> Given,
            llvm::function_ref<size_t(va_t)> Defined,
            llvm::function_ref<bool(size_t)> Closed) {
  // By function, a bit for each position.
  struct Shown {
    uint8_t Strings = 0, Numbers = 0;
    // Given what may take more than two bytes, or more than one.
    uint8_t Whole = 0, Halves = 0;
    // Given what a caller cut for it, or read, and that by a second one.
    uint8_t Cut = 0, Read = 0, Again = 0;

    void read(uint8_t Bit) {
      Again |= Read & Bit;
      Read |= Bit;
    }
  };
  std::vector<Shown> Of(Count);
  struct Edge {
    size_t From, To;
    uint8_t FromBit, ToBit;
    bool Counted = false;
  };
  std::vector<Edge> Edges;
  bool Any = false;
  for (size_t I = 0; I != Count; ++I) {
    size_t To = Count;
    va_t Last = InvalidVA;
    for (const GivenArgument &G : Given(I)) {
      if (G.To != Last)
        To = Defined(Last = G.To);
      if (To >= Count)
        continue;
      const uint8_t Bit = static_cast<uint8_t>(1u << G.Position);
      Shown &S = Of[To];
      if (G.By == Origin::Parameter) {
        // What it passes itself is what it was given.
        if (To != I || G.Own != G.Position)
          Edges.push_back({I, To, static_cast<uint8_t>(1u << G.Own), Bit});
        continue;
      }
      if (G.By == Origin::String)
        S.Strings |= Bit;
      else if (G.By == Origin::Constant)
        S.Numbers |= Bit;
      else if (G.By == Origin::Cut)
        S.Cut |= Bit;
      else if (G.By == Origin::Read)
        S.read(Bit);
      if (G.Bytes == 0)
        S.Whole |= Bit;
      else if (G.Bytes != 1)
        S.Halves |= Bit;
      Any |= G.By == Origin::Cut || G.By == Origin::Read;
    }
  }
  std::vector<GivenFacts> Told(Count);
  for (size_t I = 0; I != Count; ++I)
    Told[I].Strings = Of[I].Strings & ~Of[I].Numbers;
  if (!Any)
    return Told;
  // One with callers nothing is known of may be given anything, and so may
  // whatever it passes that on to.
  for (size_t I = 0; I != Count; ++I)
    if (!Closed(I))
      Of[I].Whole = UINT8_MAX;
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (Edge &E : Edges) {
      const Shown From = Of[E.From];
      Shown &To = Of[E.To];
      const auto Pass = [&](uint8_t Theirs, uint8_t &Ours) {
        if (!(Theirs & E.FromBit) || (Ours & E.ToBit))
          return;
        Ours |= E.ToBit;
        Changed = true;
      };
      Pass(From.Whole, To.Whole);
      Pass(From.Halves, To.Halves);
      Pass(From.Cut, To.Cut);
      if (!E.Counted && (From.Read & E.FromBit)) {
        E.Counted = Changed = true;
        To.read(E.ToBit);
      }
    }
  }
  // One caller that reads a byte may give it to a parameter of any type; two
  // of them, or one that cuts a wider value, do so for one that is a byte.
  for (size_t I = 0; I != Count; ++I) {
    const Shown &S = Of[I];
    Told[I].Halves = S.Halves & (S.Cut | S.Read) & ~S.Whole;
    Told[I].Bytes = (S.Cut | S.Again) & ~S.Halves & ~S.Whole;
  }
  return Told;
}

} // namespace neverd::fast
