//===- ResolverPrefixCache.h - Revalidated function prefix ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A flattened function prefix and its exact definition index, kept between
/// the resolver queries of one builder. Every use compares the cached
/// operations with the current instructions byte for byte and rebuilds only
/// from the first difference, so an answer never depends on a stale copy.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_JUMPTABLE_RESOLVERPREFIXCACHE_H
#define NEVERD_IR_LOW_JUMPTABLE_RESOLVERPREFIXCACHE_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace neverd::detail {

class ResolverPrefixCache {
public:
  struct Extent {
    size_t Instructions = 0;
    size_t Operations = 0;
  };

  /// Brings the cached prefix to the instructions of \p Records whose
  /// addresses lie in [Entry, Last], in address order. A cached instruction is
  /// kept only while its address, operation count and operation bytes equal
  /// the current ones; the first difference discards the rest of the copy.
  /// Cached instructions past \p Last stay unvalidated and outside the extent.
  template <typename RecordMap>
  Extent update(const RecordMap &Records, va_t Entry, va_t Last) {
    if (Entry != Start) {
      // Another function: release the previous copy's storage.
      std::vector<LowOp>().swap(Ops);
      std::vector<std::pair<va_t, size_t>>().swap(Starts);
      Positions.clear();
      Start = Entry;
    }
    Extent Result;
    bool Reusing = true;
    for (auto It = Records.lower_bound(Entry);
         It != Records.end() && It->first <= Last; ++It) {
      const std::vector<LowOp> &Source = It->second.Ops;
      if (Reusing && !sameInstruction(Result.Instructions, It->first, Source)) {
        truncate(Result.Instructions);
        Reusing = false;
      }
      if (!Reusing)
        append(It->first, Source);
      ++Result.Instructions;
      Result.Operations += Source.size();
    }
    return Result;
  }

  llvm::ArrayRef<LowOp> operations(const Extent &Prefix) const {
    return llvm::ArrayRef<LowOp>(Ops.data(), Prefix.Operations);
  }

  /// The answer and evidence of a backward scan of \p Prefix from \p From for
  /// the nearest operation whose output has \p Value's space and offset: one
  /// unit per visited operation, as ResolverExactDefinitions charges.
  /// \p Prefix must be operations() of the latest update.
  template <typename Consume>
  int previous(llvm::ArrayRef<LowOp> Prefix, int From, const NdVar &Value,
               Consume &&ConsumeWork) const {
    const int Last = std::min(From, static_cast<int>(Prefix.size()) - 1);
    if (Last < 0)
      return -1;
    if (!ConsumeWork(1))
      return -1;
    if (Prefix[Last].Output.Space == Value.Space &&
        Prefix[Last].Output.Offset == Value.Offset)
      return Last;
    int Position = -1;
    if (const auto Found = Positions.find(key(Value));
        Found != Positions.end()) {
      // Later cached positions lie past Last, so upper_bound excludes them.
      const auto After =
          std::upper_bound(Found->second.begin(), Found->second.end(), Last);
      if (After != Found->second.begin())
        Position = After[-1];
    }
    const size_t Rest = static_cast<size_t>(Last - std::max(Position, 0));
    if (Rest != 0 && !ConsumeWork(Rest))
      return -1;
    return Position;
  }

  /// The charge of appending \p Operations operations of \p Instructions
  /// instructions one at a time to an empty vector that doubles its capacity:
  /// one unit per instruction, two per operation, and for each growth twice
  /// the new capacity plus the old size.
  static uint64_t appendCharge(size_t Instructions, size_t Operations) {
    uint64_t Charge = Instructions + 2 * uint64_t(Operations);
    if (Operations != 0)
      Charge += 2;
    for (uint64_t Size = 1; Size < Operations; Size *= 2)
      Charge += 5 * Size;
    return Charge;
  }

private:
  using Key = std::pair<uint8_t, uint64_t>;
  struct KeyHash {
    size_t operator()(const Key &K) const {
      return std::hash<uint64_t>()(K.second * 0x9e3779b97f4a7c15ULL ^ K.first);
    }
  };

  static Key key(const NdVar &Value) {
    return {static_cast<uint8_t>(Value.Space), Value.Offset};
  }

  size_t end(size_t Instruction) const {
    return Instruction + 1 < Starts.size() ? Starts[Instruction + 1].second
                                           : Ops.size();
  }

  bool sameInstruction(size_t Instruction, va_t Address,
                       const std::vector<LowOp> &Source) const {
    if (Instruction >= Starts.size() || Starts[Instruction].first != Address)
      return false;
    const size_t Begin = Starts[Instruction].second;
    // Equal bytes prove equal operations. Padding differences are
    // inconclusive: compare the fields before rebuilding.
    static_assert(std::is_trivially_copyable_v<LowOp>);
    return end(Instruction) - Begin == Source.size() &&
           (Source.empty() ||
            std::memcmp(Ops.data() + Begin, Source.data(),
                        Source.size() * sizeof(LowOp)) == 0 ||
            std::equal(Source.begin(), Source.end(), Ops.begin() + Begin));
  }

  void truncate(size_t Instruction) {
    if (Instruction >= Starts.size())
      return;
    const size_t Begin = Starts[Instruction].second;
    // Positions are appended in increasing order, so each key's discarded
    // positions are its last ones.
    for (size_t I = Ops.size(); I-- > Begin;)
      Positions.find(key(Ops[I].Output))->second.pop_back();
    Ops.resize(Begin);
    Starts.resize(Instruction);
  }

  void append(va_t Address, const std::vector<LowOp> &Source) {
    Starts.emplace_back(Address, Ops.size());
    for (const LowOp &Op : Source) {
      Positions[key(Op.Output)].push_back(static_cast<int>(Ops.size()));
      Ops.push_back(Op);
    }
  }

  va_t Start = InvalidVA;
  std::vector<LowOp> Ops;
  std::vector<std::pair<va_t, size_t>> Starts;
  std::unordered_map<Key, std::vector<int>, KeyHash> Positions;
};

} // namespace neverd::detail

#endif
