//===- MedProbingLoads.h - Loads that matter for their fault ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// On Windows an access violation is an exception like any other: the
/// function itself or one of its callers may guard the access and go on. A
/// load whose value nobody reads is then still an effect, and the usual way
/// to ask whether a pointer is good.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDPROBINGLOADS_H
#define NEVERD_IR_MED_MEDPROBINGLOADS_H

#include "neverd/Common.h"
#include "neverd/ir/med/MedIR.h"

#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

/// What the exception dispatcher calls a filter, a termination handler or a
/// C++ funclet with: addresses it has made itself.
struct DispatcherArguments {
  /// The registers that hold an address in the frame of the function whose
  /// scope or state it serves.
  std::set<uint64_t> Frame;
  /// The register that holds a filter's EXCEPTION_POINTERS.
  std::optional<uint64_t> Exception;
};

/// Tells which loads of a function may raise an access violation the program
/// notices.
class ProbingLoads {
public:
  /// \p Image may be null, and \p Called is, where the exception dispatcher
  /// does not call the function.
  ProbingLoads(const MedFunc &Func, const BinaryImage *Image, Arch TheArch,
               BinaryFormat Format,
               const DispatcherArguments *Called = nullptr);

  /// Whether a load of this function can matter for its fault at all. Go's
  /// own nil checks, one for nearly every pointer a function takes, stay out
  /// of the decompiled text.
  bool possible() const { return Possible; }

  /// Whether the load at \p Index of \p Block may fault where nothing else
  /// does: its address is no place of the function's own frame or of the
  /// image, its instruction does not write there as well, and the code just
  /// before it has not been there.
  bool mayFault(const MedBlock &Block, size_t Index);

  /// Whether the store at \p Index of \p Block is a touch: it writes back to
  /// a place that may not be writable what \p Load has read there, and on some
  /// way between the two nothing is called that could have changed it.
  bool isTouch(const MedBlock &Block, size_t Index, const MedOp &Load);

private:
  /// Whether \p Address names a place of the function's own frame, of the
  /// image, of a variable of the C runtime, or of what the exception
  /// dispatcher hands it, which can always be read, or with \p Write always
  /// be written.
  bool staysMapped(const MedVar &Address, bool Write = false);
  /// Whether \p Address lies in a filter's EXCEPTION_POINTERS.
  bool inExceptionPointers(MedVar Address) const;

  /// Whether two values are computed alike: each access forms its address
  /// anew. With \p ThroughMemory they may come from two loads of one place,
  /// as every address does without optimization, whatever was stored there in
  /// between.
  bool computedAlike(const MedVar &A, const MedVar &B, bool ThroughMemory);
  bool computedAlike(const MedVar &A, const MedVar &B, bool ThroughMemory,
                     int &Budget);
  /// A conservative unsigned upper endpoint of \p Value, or none.
  std::optional<uint64_t> unsignedUpperBound(const MedVar &Value, int &Budget);
  /// An upper bound on the nonnegative displacement by which \p Address
  /// follows \p Base in their common modular machine width, when every
  /// computation along one additive path proves one.
  std::optional<uint64_t> positiveOffsetUpperBound(const MedVar &Base,
                                                   const MedVar &Address,
                                                   int &Budget);
  /// Whether the access at \p Address is entirely inside the prior access.
  bool coveredByAccess(const MedOp &Prior, const MedVar &Address,
                       uint16_t Size);

  void index();

  using ValueId = std::pair<int, int>;

  const MedFunc &Func;
  const BinaryImage *Image;
  const DispatcherArguments *Called;
  Arch TheArch;
  bool Possible;
  bool Indexed = false;
  std::map<int, const MedBlock *> Blocks;
  std::map<ValueId, const MedOp *> Definitions;
  std::map<ValueId, const PhiNode *> Phis;
  /// The calls that return the address of a variable of the C runtime.
  std::set<const MedOp *> RuntimeVariables;
  /// The answers of staysMapped for reads and for writes.
  std::map<ValueId, bool> Mapped[2];
};

/// Runs of a frame's bytes, each from its first to past its last, as
/// displacements.
using FrameByteRuns = std::vector<std::pair<int64_t, int64_t>>;

/// What each filter and termination handler among \p Funcs reads of its
/// parent's frame, by its entry, from the frame address it is given.  One that
/// passes that address on or indexes the frame is not in it.
std::map<va_t, FrameByteRuns> callbackFrameReads(std::vector<MedFunc> &Funcs,
                                                 const BinaryImage &Image);

/// The bytes of \p Func's frame that the routines an exception enters read,
/// from the stack pointer at its entry, or no answer: its filters and
/// handlers, but not its own code there.
std::optional<FrameByteRuns>
frameReadsByCallbacks(const MedFunc &Func, BinaryFormat Format,
                      const std::map<va_t, FrameByteRuns> &CallbackReads);

/// Set SourceObserved on each load of \p Funcs that may fault (ProbingLoads)
/// and whose value comes to nothing, and on the store of a touch, which writes
/// back to its place just what is there: it asks whether the page can be
/// written, and a compiler drops it as doing nothing. A value comes to nothing
/// where no effect of the function depends on it: nothing reads it, or it is
/// only kept in the function's own frame, where neither the function nor a
/// filter or handler of its scopes looks again, or it only decides between
/// ways that do the same.
/// The functions' calls and returns must be settled: before that, dead code
/// elimination counts every value a register may carry out of a block as
/// read, and marks only what no register carries either. Its marks keep such
/// a load alive until here, where they are decided anew.
void markProbingLoads(std::vector<MedFunc> &Funcs, const BinaryImage &Image);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDPROBINGLOADS_H
