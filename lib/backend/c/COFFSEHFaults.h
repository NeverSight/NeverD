//===- COFFSEHFaults.h - Values C keeps over a faulting __try ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// With `-fasync-exceptions` Clang enters an `__except` from the start of its
/// `__try` and from every call the `__try` makes.  Only a call moves what is
/// live in the `__except` out of the registers a call may change.  Where the
/// `__try` makes none, such a value can stay in one of those registers, which
/// the exception dispatch overwrites, and the code after the fault reads it
/// there.  A value the `__try` itself reads or writes is safe: Clang makes
/// those accesses volatile, so it lives in memory.
///
/// Such a value need not be one of the program: Clang computes the address of
/// a table or a wide number once for all the code that needs it, and what a
/// loop does not change once before the loop.
///
/// A definition with such a value is printed `optnone`, which keeps every
/// value that is live over a block's end in memory. One without is printed
/// `noinline`: expanded in a caller, its `__try` would do the same to the
/// caller's values.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_COFFSEHFAULTS_H
#define NEVERD_LIB_BACKEND_C_COFFSEHFAULTS_H

#include "COFFSEHTransfer.h"

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace llvm {
class BasicBlock;
class Function;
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
  /// To keep its values in memory, which rules out its expansion too.
  InMemory
};

/// What \p Fn needs, printed as C for \p TheArch. \p EndsFinally tells the
/// dispatches that print as the end of a `__finally` instead.
FaultCare
careOverFaults(const llvm::Function &Fn, Arch TheArch,
               llvm::function_ref<bool(const llvm::BasicBlock &)> EndsFinally);

/// Print \p Care before the definition it is for.
template <typename Stream> void writeFaultCare(Stream &OS, FaultCare Care) {
  if (Care == FaultCare::InMemory)
    OS << ClangWinEH << "__attribute__((optnone))\n#endif\n";
  else if (Care == FaultCare::NoInline)
    OS << "__declspec(noinline)\n";
}

} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_COFFSEHFAULTS_H
