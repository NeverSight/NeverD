//===- PushedCallWords.h - Words pushed before a nested call ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The stack words that reach an i386 call across the calls that compute its
/// other arguments.
///
/// A compiler that pushes arguments from right to left can make one of those
/// calls between two pushes:
///
///   push x               the second argument of f
///   push a
///   call g
///   add  esp, 4          or a `ret 4` in g
///   push eax             its first one
///   call f
///
/// A callee writes the words it takes and what lies below the stack pointer.
/// What was pushed before them it reaches only through an address the function
/// handed out.  So x is lost only where the stack pointer rose above it, where
/// g takes it, or where a write may have hit it.
///
/// How many words g takes its `ret N` or its own recovery says.  Failing both,
/// a caller that cleans up right behind the call does, if g pops none: it
/// frees them all, or stores the next call's words over some of them
/// (`add esp, 4; fstp qword ptr [esp]` behind three words).  Of a callee
/// behind a pointer nobody says that it pops none.  There the cleanup can
/// belong to an earlier call alone, whose words were still on the stack, and
/// counts only where none were.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_ABI_X86_PUSHEDCALLWORDS_H
#define NEVERD_IR_MED_ABI_X86_PUSHEDCALLWORDS_H

#include "../MedABIPassDetail.h"
#include "../MedStackDeltaCache.h"

#include "neverd/ir/med/MedOwnFramePlaces.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace neverd {
namespace libc {
struct LibCVariadicForward;
}

/// Serves one function while recoverCallAbi goes through its calls.  Every
/// place is the distance from the stack pointer at the function's entry.
class PushedCallWords {
public:
  /// The bytes of stack words that the routine a call enters takes, where the
  /// image has that routine and their number is fixed.
  using ByCallee = llvm::function_ref<std::optional<int64_t>(const MedOp &)>;
  /// \p Own gives the places the function uses for more than storing to them.
  PushedCallWords(const MedFunc &Func, const TargetRegInfo &TRI,
                  const MedBlockIdIndex &Blocks, MedStackDeltaCache &Deltas,
                  llvm::function_ref<const OwnFramePlaces &()> Own,
                  ByCallee Routine, const BinaryImage *Win32Image);
  PushedCallWords(const PushedCallWords &) = delete;
  PushedCallWords &operator=(const PushedCallWords &) = delete;

  /// A Win32 call can read its target from a local just above its arguments.
  /// Return its entry-relative position for a load by the call or a
  /// verified reload into the target register during argument setup.
  std::optional<int64_t> frameTarget(const MedBlock &Block, size_t Index,
                                     int64_t CallStack) const;

  /// A Win32 CRT output import whose stack words may include private spills.
  const libc::LibCVariadicForward *printfRoutine(const MedCallInfo &Call) const;

  /// For a composite word, count the bytes the argument scan attributed
  /// to this exact store at its offset within the word.
  using BytesFromStore =
      llvm::function_ref<unsigned(size_t, unsigned, const MedVar &)>;

  /// The end of the Win32 CRT arguments when every following word is
  /// reloaded from a private spill to supply one of those arguments.
  std::optional<size_t> printfSpills(const AbiCallContext &C,
                                     const libc::LibCVariadicForward &Print,
                                     llvm::ArrayRef<MedVar> Args,
                                     llvm::ArrayRef<int64_t> Offsets,
                                     BytesFromStore Reaching) const;

  /// What recovery found at the call at \p Index: the bytes of stack words it
  /// takes, where their number is fixed, and whether its callee is known to
  /// leave them to its caller where no pop is modelled behind it.
  void record(const MedBlock &Block, size_t Index, std::optional<int64_t> Bytes,
              bool CallerCleans);

  /// The bytes of stack words that call takes.
  struct Taken {
    int64_t Bytes = 0;
    /// The callee's own count, or else the cleanup behind the call, which may
    /// free the words of earlier calls too.
    bool FromCallee = false;
    /// Whether the cleanup counts only if no earlier call left words behind.
    bool IfAlone = false;
  };
  std::optional<Taken> taken(const MedBlock &Block, size_t Index);

  /// Whether a later call takes the word at \p Place, which is still there
  /// when the call at \p Index returns: it was pushed for that one.
  bool takenLater(const MedBlock &Block, size_t Index, int64_t Place);

  /// What a stored value leaves in one word: \p Value from byte \p Offset on,
  /// or the join of that index in the caller's CallSetupStackJoins.
  struct Reaching {
    MedVar Value;
    uint16_t Offset = 0;
    std::optional<size_t> Join;
  };
  /// Which words to look for.
  struct Terms {
    /// Only one its store pushed, as nothing says that the call takes it.
    bool Pushed = false;
    /// Only across calls whose callee says what it takes.
    bool KnownCallees = false;
    /// Which values can be an argument.
    llvm::function_ref<bool(const MedVar &)> Accepts;
  };
  /// The word at \p Place where the call at \p Index of \p Block runs, if every
  /// way there stores one.  A join it needs is added to \p Joins.
  std::optional<Reaching> reaching(const MedBlock &Block, size_t Index,
                                   int64_t Place, const Terms &Wanted,
                                   CallSetupStackJoins &Joins);

  /// Forgets everything but the recorded callees: operations behind the call
  /// being recovered moved.
  void invalidate();

private:
  enum class EventKind : uint8_t { Stack, Store, Call, Barrier };
  /// An operation that says something of the words on the stack.
  struct Event {
    EventKind Kind;
    size_t Index; // in the block's operations
    /// The stack pointer it runs with.
    std::optional<int64_t> Stack;
    /// The stack pointer it leaves, or where it stores.
    std::optional<int64_t> Place;
  };
  /// A word on the way back from the call that asks.
  struct Query {
    int64_t Place;
    bool Pushed;
    bool KnownCallees;
    /// Behind a call whose cleanup counts only if it was the only one: the
    /// highest stack pointer since.  Words of an earlier call above it were
    /// still there.
    std::optional<int64_t> High;
    auto key() const { return std::tie(Place, Pushed, KnownCallees, High); }
    bool operator<(const Query &O) const { return key() < O.key(); }
  };
  struct Stored {
    MedVar Value;
    uint16_t Offset;
    bool operator==(const Stored &O) const {
      return Value == O.Value && Value.Size == O.Value.Size &&
             Offset == O.Offset;
    }
  };
  /// Unknown, one stored word, or the join of that index in Nodes.
  using Held = std::variant<std::monostate, Stored, size_t>;
  struct Node {
    int BlockId;
    std::vector<std::pair<int, Held>> Args;
    /// What it is where it joins no two different words.
    std::optional<Held> Same;
  };
  using ExportedJoins = std::map<size_t, std::optional<size_t>>;

  bool isStackPointer(const MedVar &V) const;
  void collectEvents();
  size_t position(const MedBlock &Block) const {
    return static_cast<size_t>(&Block - Func.Blocks.data());
  }
  const std::vector<Event> &eventsOf(size_t Block);
  /// The first event at or behind an operation.
  size_t eventAt(size_t Block, size_t Index);
  std::pair<int64_t, int64_t> poppedAndCleaned(size_t Block, size_t At);
  std::optional<Taken> takenAt(size_t Block, size_t At);
  bool crossesCall(size_t Block, size_t At, Query &Q);
  bool crossesUnplacedWrite(const Event &E, Query &Q);
  Held before(size_t Block, size_t End, Query Q, unsigned Depth);
  Held resolve(Held Word) const;
  void settle(size_t First);
  std::optional<size_t> exportJoin(size_t Index, const Terms &Wanted,
                                   CallSetupStackJoins &Joins,
                                   ExportedJoins &Exported) const;

  const MedFunc &Func;
  const TargetRegInfo &TRI;
  const MedBlockIdIndex &Blocks;
  MedStackDeltaCache &Deltas;
  const llvm::function_ref<const OwnFramePlaces &()> Own;
  const ByCallee Routine;
  const BinaryImage *Win32Image;
  const int64_t Word;

  struct Callee {
    std::optional<int64_t> Bytes;
    bool CallerCleans;
  };
  std::map<std::pair<size_t, size_t>, Callee> Callees; // by block and index
  std::vector<std::vector<Event>> Events;              // by block; may be empty
  std::vector<Node> Nodes;
  std::map<std::pair<size_t, Query>, Held> EntryWords;
  size_t Remaining = 0;
};

} // namespace neverd

#endif // NEVERD_IR_MED_ABI_X86_PUSHEDCALLWORDS_H
