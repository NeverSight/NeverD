//===- COFFSEHFaults.h - Values C keeps over a faulting __try ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// With `-fasync-exceptions` Clang enters an `__except` from the start of its
/// `__try` and from every call the `__try` makes, and knows of no way there
/// from an instruction that faults.  What is live in the `__except` can stay in
/// a register that the exception dispatch overwrites, or that code of the
/// `__try` behind the last call uses for something else, and the code after
/// the fault reads that.  A value the `__try` itself reads or writes is safe:
/// Clang makes those accesses volatile, so it lives in memory.
///
/// Such a value need not be one of the program: Clang computes the address of
/// a table or a wide number once for all the code that needs it, and what a
/// loop does not change once before the loop.
///
/// A `__try` with such a value begins with a hold (COFFSEHHolds.h), which
/// keeps in memory what its handler needs. Where that cannot be told, the
/// definition is printed `optnone`, which keeps there every value that is live
/// over a block's end. A definition with a `__try` that can fault is
/// `noinline` in any case: expanded in a caller, the `__try` would do the same
/// to the caller's values.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_COFFSEHFAULTS_H
#define NEVERD_LIB_BACKEND_C_COFFSEHFAULTS_H

#include "COFFSEHTransfer.h"

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
class BasicBlock;
class CallBase;
class Function;
class Instruction;
} // namespace llvm

namespace neverd::c_stub {

/// Whether a C compiler knows \p Name as a library routine, so that a call of
/// it may be expanded in place or folded away.
bool isCompilerKnownRoutine(llvm::StringRef Name);

/// What the code of a printed function computes from constants alone.  A
/// compiler makes one computation of several such, at the nearest point all
/// the code that needs it lies behind.
class ConstantComputations {
public:
  enum class Kind : uint8_t {
    /// The address of a function or of the program's data.
    Address,
    /// The address of a local variable.
    FrameAddress,
    /// A number no instruction holds as its operand.
    Number,
    /// An operation that needs such a number of its own.
    Operation
  };

  /// The function as \p Points points of its code, entered at the first.
  explicit ConstantComputations(size_t Points) : Next(Points) {}

  /// Control goes on from \p From at \p To, by itself or by an exception.
  void go(size_t From, size_t To) { Next[From].push_back(To); }
  /// \p Point needs what \p Key stands for among those of kind \p What.
  void need(size_t Point, Kind What, uint64_t Key) {
    Needs[{What, Key}].push_back(Point);
  }
  /// \p Point calls a function whose code may be expanded there. That code
  /// may need any address.
  void expand(size_t Point) { Expanded.push_back(Point); }

  /// Whether one computation may come before an exception that enters
  /// \p Handler and also serve the code behind it.
  bool spanFault(size_t Handler) const;

private:
  std::vector<llvm::SmallVector<size_t, 2>> Next;
  std::map<std::pair<Kind, uint64_t>, std::vector<size_t>> Needs;
  std::vector<size_t> Expanded;
};

/// Whether \p TheArch needs instructions of its own to put the \p Bytes bytes
/// wide number \p Value into a register, which a compiler shares.
bool isWideNumber(uint64_t Value, unsigned Bytes, Arch TheArch);

/// What a printed definition asks of its compiler, so that no value is lost
/// over a fault that enters an `__except`.
enum class FaultCare : uint8_t {
  None,
  /// Not to expand it in a caller.
  NoInline,
  /// That, and what the holds that begin some of its `__try`s say
  /// (finishHeldDefinition).
  Held,
  /// To keep all its values in memory, which rules out its expansion too.
  InMemory
};

/// What a function needs, printed as C, and the dispatches of the `__try`s
/// that begin with a hold.
struct FaultPlan {
  FaultCare Care = FaultCare::None;
  llvm::SmallPtrSet<const llvm::BasicBlock *, 4> Held;
};

/// The plan for \p Fn, printed for \p TheArch. \p EndsFinally tells the
/// dispatches that print as the end of a `__finally` instead, \p MayRaise the
/// instructions that, printed, may raise an exception, and \p CalleeName the
/// name a call prints its callee by, if it prints one.
FaultPlan careOverFaults(
    const llvm::Function &Fn, Arch TheArch,
    llvm::function_ref<bool(const llvm::BasicBlock &)> EndsFinally,
    llvm::function_ref<bool(const llvm::Instruction &)> MayRaise,
    llvm::function_ref<std::string(const llvm::CallBase &)> CalleeName);

/// Print \p Care, which is not Held, before the definition it is for.
template <typename Stream> void writeFaultCare(Stream &OS, FaultCare Care) {
  if (Care == FaultCare::InMemory)
    OS << ClangWinEH << "__attribute__((optnone))\n#endif\n";
  else if (Care == FaultCare::NoInline)
    OS << "__declspec(noinline)\n";
}

} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_COFFSEHFAULTS_H
