//===- FastKept.h - Readings kept from one pass to the next ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The functions of an image are walked before any is evaluated, for what
/// their walks alone say to their callers; the first pass evaluates every
/// function to find what its callers need to know besides; and the second
/// writes its text from the same body, read again with what the first found
/// of its callees. Most of what was found says nothing an evaluation asks,
/// and the body comes out as it was. So a walk is kept until its function is
/// evaluated, and a body, without the operations it was evaluated from, until
/// its text is written, each packed to about a third of what it was. What they
/// may take together is bounded: a function whose walk or body is not kept is
/// read again, to the same text.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTKEPT_H
#define NEVERD_LIB_FAST_FASTKEPT_H

#include "FastEvaluate.h"
#include "FastExplore.h"
#include "FastGraph.h"
#include "FastValue.h"

#include "neverd/support/ItemPacking.h"

#include "llvm/ADT/SmallVector.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace neverd::fast {

/// What a reading leaves of a function for the stages that follow it.
struct ReadParts {
  ExploredFunction &Function;
  FunctionGraph &Graph;
  ValueGraph &Values;
  FunctionBody &Body;

  /// Gives \p Visit each array of the parts, always in the same order. They
  /// all hold plain data. The walk's operations are not among them, nor what
  /// its instructions were ordered by: they are found by address without.
  template <typename Fn> void eachArray(Fn Visit) const {
    Visit(Function.Instructions);
    Visit(Function.FusedRuns);
    Graph.eachArray(Visit);
    Values.eachArray(Visit);
    Body.eachArray(Visit);
  }
};

/// The room a worker packs what it keeps in, and takes it up again from.
struct KeptRoom {
  packing::Packer Packed;
  packing::Unpacker::Buffer Items;
};

/// The parts of one reading, their arrays packed one after another.
class KeptBody {
public:
  /// Packs \p Parts, whose walk is finished but for releasing its
  /// operations, in \p Room, and takes a copy.
  KeptBody(const ReadParts &Parts, packing::Packer &Room);
  /// What the arrays of \p Parts take as they are.
  static size_t arrayBytes(const ReadParts &Parts);
  /// Whether \p Parts can be kept at all.
  static bool holds(const ReadParts &Parts) {
    return Parts.Body.Equations.empty();
  }
  /// Puts them back into \p Parts, which keep their own room.
  void restore(const ReadParts &Parts, packing::Unpacker::Buffer &Room) const;
  /// What they take here.
  size_t bytes() const { return Bytes; }

  /// What the evaluation took of what was known of the function and its
  /// callees (BlockEvaluator::factsTaken()), as one number.
  uint64_t Facts = 0;
  /// Whether that includes the bounds of what its callees return, which its
  /// computed jumps were resolved with; every word its callees take on the
  /// stack, which constants it was taken to keep in its frame were held
  /// against; and what it passes on where it leaves by a jump.
  bool AsksResults = false;
  bool AsksWords = false;
  bool Leaves = false;
  /// Whether it returns a value on the register stack.
  bool ReturnsOnStack = false;

private:
  /// What is no array, packed before them.
  struct Head;
  std::unique_ptr<WalkPlaces> Places;
  std::unique_ptr<std::byte[]> Items;
  size_t Bytes = 0;
};

/// One walk with its operations, as FunctionExplorer::explore() left it.
class KeptWalk {
public:
  /// Packs \p Function in \p Room, and takes a copy.
  KeptWalk(const ExploredFunction &Function, packing::Packer &Room);
  /// Puts it back into \p Function, whose shared lifts are of \p Table.
  void restore(ExploredFunction &Function, const LiftTemplates::Table &Table,
               packing::Unpacker::Buffer &Room) const;
  /// What the arrays of \p Function take as they are.
  static size_t arrayBytes(const ExploredFunction &Function) {
    return Function.Instructions.size() * sizeof(ExploredInstruction) +
           Function.Ops.storedBytes();
  }
  /// What they take here.
  size_t bytes() const { return Bytes; }

  /// The calls the walk may yet go on after, and whether it went on after
  /// any already (FunctionExplorer::followInferredEnds()).
  llvm::SmallVector<FunctionExplorer::InferredEnd, 0> Ends;
  bool FollowedEnds = false;
  /// Reserved for a listing. A repeated summary needs a fresh walk, for
  /// example after learning that a call does not return.
  bool ForListing = false;
  /// The cases of its computed jumps the walk went on to, by the address of
  /// the jump. The code on the way to each jump alone names them: the
  /// function's values have to say the same.
  std::vector<JumpCases> Cases;

private:
  /// What is no array, packed before them.
  struct Head;
  std::unique_ptr<WalkPlaces> Places;
  std::unique_ptr<std::byte[]> Items;
  size_t Bytes = 0;
};

/// The kept walks and bodies of one reading of an image, by the number of the
/// function. Workers may use it at once, each for functions of its own.
class KeptReadings {
public:
  /// For \p Count functions, whose walks and bodies may take \p Bound bytes
  /// together.
  KeptReadings(size_t Count, size_t Bound)
      : Bodies(Count), Walks(Count), Bound(Bound) {}
  /// Keeps \p Parts, of a finished reading, as function \p I's body, or the
  /// walk \p Function holds as its walk, in place of any it has; null where
  /// they cannot be kept or there is no more room for them.
  KeptBody *keepBody(size_t I, const ReadParts &Parts, KeptRoom &Room);
  KeptWalk *keepWalk(size_t I, const ExploredFunction &Function,
                     KeptRoom &Room);
  void dropBody(size_t I) { drop(Bodies, I); }
  void dropWalk(size_t I) { drop(Walks, I); }
  const KeptBody *body(size_t I) const { return find(Bodies, I); }
  const KeptWalk *walk(size_t I, bool Listing = false) const {
    const auto *W = find(Walks, I);
    return W && W->ForListing == Listing ? W : nullptr;
  }
  void keepForListing(size_t I) { Walks[I]->ForListing = true; }

private:
  template <typename Item> using Items = std::vector<std::unique_ptr<Item>>;
  template <typename Item> void drop(Items<Item> &From, size_t I) {
    if (I >= From.size() || !From[I])
      return;
    Held.fetch_sub(From[I]->bytes(), std::memory_order_relaxed);
    From[I].reset();
  }
  template <typename Item> static Item *find(const Items<Item> &In, size_t I) {
    return I < In.size() ? In[I].get() : nullptr;
  }
  /// Keeps in \p To the \p Item made of \p Parts, if there is room.
  template <typename Item, typename Parts>
  Item *keep(std::unique_ptr<Item> &To, const Parts &From, KeptRoom &Room);

  Items<KeptBody> Bodies;
  Items<KeptWalk> Walks;
  const size_t Bound;
  std::atomic<size_t> Held{0};
};

/// What the walks and bodies kept in one reading of \p CodeBytes of code may
/// take together, or what a test asked for in its place.
size_t keptBound(uint64_t CodeBytes);
void setKeptBound(std::optional<size_t> Bytes);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTKEPT_H
