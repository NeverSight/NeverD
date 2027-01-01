//===- FastKept.cpp - Readings kept from one pass to the next -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastKept.h"

#include "neverd/fast/Limits.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <limits>
#include <span>
#include <type_traits>
#include <utility>

using namespace neverd;
using namespace neverd::fast;

template <typename Array>
using ItemOf = typename std::remove_cvref_t<Array>::value_type;

template <typename Array>
static uint32_t add(packing::Packer &To, const Array &Items) {
  assert(Items.size() <= std::numeric_limits<uint32_t>::max());
  To.add(std::span<const ItemOf<Array>>(Items));
  return static_cast<uint32_t>(Items.size());
}

template <typename Array>
static void take(packing::Unpacker &From, uint32_t Count, Array &Items) {
  const std::span<const ItemOf<Array>> Next = From.next<ItemOf<Array>>(Count);
  Items.assign(Next.begin(), Next.end());
}

struct KeptBody::Head {
  static constexpr size_t Arrays = 24;
  va_t Entry;
  uint32_t EntryBlock;
  bool Topological;
  WalkMarks Walk;
  BodyMarks Evaluated;
  std::array<uint32_t, Arrays> Counts;
};

size_t KeptBody::arrayBytes(const ReadParts &Parts) {
  size_t Bytes = 0;
  Parts.eachArray([&](const auto &Array) {
    Bytes += Array.size() * sizeof(ItemOf<decltype(Array)>);
  });
  return Bytes;
}

KeptBody::KeptBody(const ReadParts &Parts, packing::Packer &Room) {
  if (!Parts.Function.WalkPlaces::empty())
    Places = std::make_unique<WalkPlaces>(Parts.Function);
  Head First = {
      Parts.Function.Entry, Parts.Graph.Entry, Parts.Graph.Topological,
      Parts.Function,       Parts.Body,        {}};
  size_t Next = 0;
  Parts.eachArray([&](const auto &Array) {
    assert(Array.size() <= std::numeric_limits<uint32_t>::max());
    First.Counts[Next++] = static_cast<uint32_t>(Array.size());
  });
  assert(Next == Head::Arrays);
  Room.clear();
  Room.add(std::span<const Head>(&First, 1));
  Parts.eachArray([&](const auto &Array) { add(Room, Array); });
  Items = Room.copy();
  Bytes = Room.size();
}

void KeptBody::restore(const ReadParts &Parts,
                       packing::Unpacker::Buffer &Room) const {
  packing::Unpacker From(Items.get(), Room);
  const Head First = From.next<Head>(1).front();
  ExploredFunction &Function = Parts.Function;
  Function.clear();
  Function.Entry = First.Entry;
  static_cast<WalkMarks &>(Function) = First.Walk;
  if (Places)
    static_cast<WalkPlaces &>(Function) = *Places;
  Parts.Graph.Entry = First.EntryBlock;
  Parts.Graph.Topological = First.Topological;
  static_cast<BodyMarks &>(Parts.Body) = First.Evaluated;
  Parts.Body.Equations.clear();
  size_t Next = 0;
  Parts.eachArray(
      [&](auto &Array) { take(From, First.Counts[Next++], Array); });
  Parts.Graph.indexDominators();
  Parts.Values.forgetValueIndex();
}

struct KeptWalk::Head {
  va_t Entry;
  WalkMarks Marks;
  WalkOperations::Lying Operations;
  uint32_t Instructions;
  uint32_t FusedRuns;
};

KeptWalk::KeptWalk(const ExploredFunction &Function, packing::Packer &Room) {
  if (!Function.WalkPlaces::empty())
    Places = std::make_unique<WalkPlaces>(Function);
  const Head First = {Function.Entry, Function, Function.Ops.lying(),
                      static_cast<uint32_t>(Function.Instructions.size()),
                      static_cast<uint32_t>(Function.FusedRuns.size())};
  Room.clear();
  Room.add(std::span<const Head>(&First, 1));
  add(Room, Function.Instructions);
  add(Room, Function.FusedRuns);
  Function.Ops.pack(Room);
  Items = Room.copy();
  Bytes = Room.size();
}

void KeptWalk::restore(ExploredFunction &Function,
                       const LiftTemplates::Table &Table,
                       packing::Unpacker::Buffer &Room) const {
  packing::Unpacker From(Items.get(), Room);
  const Head First = From.next<Head>(1).front();
  Function.clear();
  Function.Entry = First.Entry;
  static_cast<WalkMarks &>(Function) = First.Marks;
  if (Places)
    static_cast<WalkPlaces &>(Function) = *Places;
  take(From, First.Instructions, Function.Instructions);
  take(From, First.FusedRuns, Function.FusedRuns);
  Function.Ops.unpack(First.Operations, From, Table);
}

static constexpr size_t NoneAsked = std::numeric_limits<size_t>::max();
static std::atomic<size_t> BoundAsked{NoneAsked};

size_t neverd::fast::keptBound(uint64_t CodeBytes) {
  const size_t Asked = BoundAsked.load(std::memory_order_relaxed);
  if (Asked != NoneAsked)
    return Asked;
  return std::max<size_t>(fast::limits::kKeptReadingBytes,
                          CodeBytes * fast::limits::kKeptBytesPerCodeByte);
}

void neverd::fast::setKeptBound(std::optional<size_t> Bytes) {
  BoundAsked.store(Bytes.value_or(NoneAsked), std::memory_order_relaxed);
}

template <typename Item, typename Parts>
Item *KeptReadings::keep(std::unique_ptr<Item> &To, const Parts &From,
                         KeptRoom &Room) {
  if (Held.load(std::memory_order_relaxed) +
          Item::arrayBytes(From) / fast::limits::kMostPackedTimes >=
      Bound)
    return nullptr;
  auto Kept = std::make_unique<Item>(From, Room.Packed);
  const size_t Bytes = Kept->bytes();
  if (Held.fetch_add(Bytes, std::memory_order_relaxed) + Bytes > Bound) {
    Held.fetch_sub(Bytes, std::memory_order_relaxed);
    return nullptr;
  }
  To = std::move(Kept);
  return To.get();
}

KeptBody *KeptReadings::keepBody(size_t I, const ReadParts &Parts,
                                 KeptRoom &Room) {
  dropBody(I);
  if (I >= Bodies.size() || !KeptBody::holds(Parts))
    return nullptr;
  return keep(Bodies[I], Parts, Room);
}

KeptWalk *KeptReadings::keepWalk(size_t I, const ExploredFunction &Function,
                                 KeptRoom &Room) {
  dropWalk(I);
  return I < Walks.size() ? keep(Walks[I], Function, Room) : nullptr;
}
