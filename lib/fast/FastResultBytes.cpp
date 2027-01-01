//===- FastResultBytes.cpp - How many bytes functions return --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How many bytes of the integer result register the functions of an image
/// return there, from what their code leaves in it, from the functions they
/// hand back the result of, and from what their callers read.
///
//===----------------------------------------------------------------------===//

#include "FastResultBytes.h"

#include <algorithm>

namespace neverd::fast {

unsigned ResultShape::bytes(unsigned Read, unsigned From) const {
  if (const unsigned Known = settled())
    return Known;
  // Code that hands back a result as it is returns no more of it than the
  // function called does, though a caller copies the whole register.
  if (const unsigned Said = Read && From ? std::min(Read, From) : Read + From)
    return Said;
  // A zero beside what a call through a pointer returned may be a pointer's.
  return Open && !Number ? 0 : Usual;
}

std::vector<uint8_t> observedPairResults(const IndexLists &From,
                                         size_t Observed) {
  // One missing half rules out every function that hands the result back.
  // Propagate that fact backwards once, including around cycles.
  std::vector<uint8_t> Missing(From.size());
  std::vector<size_t> Work;
  const auto Reject = [&](size_t I) {
    if (!Missing[I]) {
      Missing[I] = 1;
      Work.push_back(I);
    }
  };
  for (size_t I = 0; I < From.size(); ++I)
    for (size_t Source : From[I])
      if (Source == IndexLists::None) {
        Reject(I);
        break;
      }
  if (!Work.empty()) {
    const IndexLists Users = From.inverted(From.size());
    while (!Work.empty()) {
      const size_t I = Work.back();
      Work.pop_back();
      for (size_t User : Users[I])
        Reject(User);
    }
  }

  // Only surviving callers can observe their sources. If one exit of a
  // wrapper ruled it out, another exit cannot establish a pair on its own.
  std::vector<uint8_t> Pair(From.size());
  const auto Show = [&](size_t I) {
    if (!Missing[I] && !Pair[I]) {
      Pair[I] = 1;
      Work.push_back(I);
    }
  };
  for (size_t I = 0; I < Observed; ++I)
    Show(I);
  while (!Work.empty()) {
    const size_t I = Work.back();
    Work.pop_back();
    for (size_t Source : From[I])
      Show(Source);
  }
  return Pair;
}

std::vector<uint8_t> settledResultBytes(llvm::ArrayRef<ResultShape> Shapes,
                                        const IndexLists &From,
                                        const IndexLists &Users) {
  const size_t Count = Shapes.size();
  std::vector<uint8_t> Settled(Count, 0);
  const auto Now = [&](size_t I) -> uint8_t {
    const ResultShape &Shape = Shapes[I];
    if (const unsigned Own = Shape.settled())
      return static_cast<uint8_t>(Own);
    uint8_t Widest = 0;
    bool All = !Shape.Open && !From[I].empty();
    for (const size_t Source : From[I]) {
      const uint8_t Theirs = Source == IndexLists::None ? 0 : Settled[Source];
      Widest = std::max(Widest, Theirs);
      All &= Theirs != 0;
    }
    return All ? Widest : uint8_t(0);
  };
  std::vector<size_t> Work;
  const auto Settle = [&](size_t I) {
    if (const uint8_t Bytes = Now(I); Bytes > Settled[I]) {
      Settled[I] = Bytes;
      Work.push_back(I);
    }
  };
  for (size_t I = 0; I < Count; ++I)
    Settle(I);
  while (!Work.empty()) {
    const size_t I = Work.back();
    Work.pop_back();
    for (const size_t User : Users[I])
      Settle(User);
  }
  return Settled;
}

std::vector<uint8_t> resultBytes(llvm::ArrayRef<ResultShape> Shapes,
                                 const IndexLists &From,
                                 const IndexLists &Users,
                                 llvm::ArrayRef<uint8_t> Settled,
                                 std::vector<uint8_t> Read) {
  const size_t Count = Shapes.size();
  std::vector<size_t> Work;
  // What callers read of a function's result is read of every result it
  // hands back.
  const auto HandsBack = [&](size_t I, uint8_t Bytes) {
    for (const size_t Source : From[I]) {
      if (Source == IndexLists::None || Settled[Source] ||
          Read[Source] >= Bytes)
        continue;
      Read[Source] = Bytes;
      Work.push_back(Source);
    }
  };
  for (size_t I = 0; I < Count; ++I)
    HandsBack(I, Read[I]);
  while (!Work.empty()) {
    const size_t I = Work.back();
    Work.pop_back();
    HandsBack(I, Read[I]);
  }

  // Each of the others once those it hands back the result of are known. Of
  // functions that hand back each other's, the first is taken without them.
  std::vector<uint8_t> Bytes(Settled.begin(), Settled.end());
  std::vector<uint8_t> Known(Count, 0);
  std::vector<uint32_t> Waits(Count, 0);
  for (size_t I = 0; I < Count; ++I)
    Known[I] = Settled[I] != 0;
  for (size_t I = 0; I < Count; ++I) {
    if (Known[I])
      continue;
    for (const size_t Source : From[I])
      Waits[I] += Source != IndexLists::None && !Known[Source];
    if (!Waits[I])
      Work.push_back(I);
  }
  const auto Decide = [&](size_t I) {
    unsigned Widest = 0;
    bool All = !Shapes[I].Open;
    for (const size_t Source : From[I]) {
      if (Source != IndexLists::None && !Known[Source])
        continue;
      const unsigned Theirs = Source == IndexLists::None ? 0 : Bytes[Source];
      Widest = std::max(Widest, Theirs);
      All &= Theirs != 0;
    }
    Bytes[I] = static_cast<uint8_t>(Shapes[I].bytes(Read[I], All ? Widest : 0));
    Known[I] = 1;
    for (const size_t User : Users[I])
      if (!Known[User] && --Waits[User] == 0)
        Work.push_back(User);
  };
  for (size_t First = 0;; ++First) {
    while (!Work.empty()) {
      const size_t I = Work.back();
      Work.pop_back();
      Decide(I);
    }
    while (First < Count && Known[First])
      ++First;
    if (First == Count)
      return Bytes;
    Decide(First);
  }
}

} // namespace neverd::fast
