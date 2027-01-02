//===- FrameAddressWalk.h - What a chosen frame address reaches -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The frame bytes a function reaches through an address that two ways choose
/// between, or a loop moves. MedIR finds the frame's objects by them, and LLVM
/// IR and HighC check each address against its object.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_FRAMEADDRESSWALK_H
#define NEVERD_IR_FRAMEADDRESSWALK_H

#include "neverd/ir/FrameRegion.h"
#include "neverd/ir/Limits.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseMapInfo.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {

/// Follows a frame address from where one way brings it through the values made
/// of it. It points into the object it starts in, so what is reached through it
/// lies there too. The first turn of a loop tells where that is, but for what
/// lies before the start of an address that loops only move ahead: such a byte
/// is reached once they have, as the last character of a string is from its
/// end.
template <typename ValueT, typename InfoT = llvm::DenseMapInfo<ValueT>>
class FrameAddressWalk {
public:
  struct Place {
    ValueT Value;
    int64_t Disp;
  };

  FrameAddressWalk(const ValueT &Value, int64_t Start) : Start(Start) {
    Seen[Value].push_back(Start);
    Steps.push_back({{Value, Start}, 0});
  }

  /// The next value that holds such an address, and where that leads.
  std::optional<Place> next() {
    if (Next == Steps.size())
      return std::nullopt;
    return Steps[Next++].At;
  }

  /// Notes that \p Value, made of the one next() gave last, leads to \p Disp.
  /// Returns true only for a back edge that moves the address. Two fixed
  /// arms reaching the same value at different places are not a loop.
  bool leadsTo(const ValueT &Value, int64_t Disp) {
    llvm::SmallVector<int64_t, 2> &Places = Seen[Value];
    const size_t From = Next - 1;
    if (!Places.empty())
      for (size_t I = From;; I = Steps[I].From) {
        if (InfoT::isEqual(Steps[I].At.Value, Value)) {
          Ahead |= Disp > Steps[I].At.Disp;
          Back |= Disp < Steps[I].At.Disp;
          return Disp != Steps[I].At.Disp;
        }
        if (!I)
          break;
      }
    if (llvm::is_contained(Places, Disp))
      return false;
    if (Places.size() == limits::ir::kMaxFrameAddressPlaces) {
      Complete = false;
      return false;
    }
    Places.push_back(Disp);
    Steps.push_back({{Value, Disp}, From});
    return false;
  }

  /// Notes that the function reaches \p Bytes at \p Disp, or with none hands on
  /// the address there.
  void reaches(int64_t Disp, uint64_t Bytes) {
    Reached.push_back({Disp, Disp + static_cast<int64_t>(Bytes)});
  }

  /// Whether no value had more places than the walk follows.
  bool complete() const { return Complete; }

  /// What the object holds of the bytes noted.
  std::vector<FrameRegion> reached() const {
    std::vector<FrameRegion> Runs;
    for (FrameRegion Run : Reached) {
      if (Ahead && !Back && Run.Begin < Start) {
        if (Run.End <= Start)
          continue;
        Run.Begin = Start;
      }
      Runs.push_back(Run);
    }
    return Runs;
  }

private:
  struct Step {
    Place At;
    size_t From;
  };

  int64_t Start;
  std::vector<Step> Steps;
  size_t Next = 0;
  llvm::DenseMap<ValueT, llvm::SmallVector<int64_t, 2>, InfoT> Seen;
  std::vector<FrameRegion> Reached;
  /// Which ways loops move the address.
  bool Ahead = false;
  bool Back = false;
  bool Complete = true;
};

} // namespace neverd

#endif // NEVERD_IR_FRAMEADDRESSWALK_H
