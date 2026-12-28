//===- FrameVariables.h - What a function keeps in its frame --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The variables debug information puts into one function's frame, by the
/// distance of their first byte from the stack pointer at the entry.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_FRAMEVARIABLES_H
#define NEVERD_LIB_DEBUG_FRAMEVARIABLES_H

#include "neverd/debug/DebugContext.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {

/// Variables of different scopes may share storage, and a place tells the
/// variable it holds only where all that touch it agree.  Whoever asks takes
/// the type of the variable for how far a pointer to its first byte reaches,
/// so an answer never names a shorter one than any that may begin there.
///
/// Add every variable, settle once, then ask.
class FrameVariables {
public:
  /// \p Variable begins \p Place bytes from the stack pointer at the entry.
  void add(int64_t Place, VariableSym Variable);
  /// \p Variable is in memory, but no one knows where.
  void addElsewhere(const VariableSym &Variable);
  /// Some of the function's variables could not be read.
  void addUnread() { Unread = true; }
  void settle();

  /// The variable that begins \p Place bytes from the stack pointer at the
  /// entry.  Without a name where several of one type begin there, and without
  /// a type where one of unknown place or extent may be larger.
  std::optional<VariableSym> at(int64_t Place) const;

  /// Calls \p Visit with the name of each variable whose place is known.
  void forEachName(llvm::function_ref<void(llvm::StringRef)> Visit) const {
    for (const Object &Known : Objects)
      Visit(Known.Variable.Name);
  }

private:
  struct Object {
    int64_t Begin;
    int64_t End;
    /// Where the longest of this one and those before it ends.
    int64_t Reach;
    VariableSym Variable;
  };
  /// In the order of their begins, once settled.
  std::vector<Object> Objects;
  /// The largest variable of unknown place.
  uint64_t Elsewhere = 0;
  bool Unread = false;
};

} // namespace neverd

#endif // NEVERD_LIB_DEBUG_FRAMEVARIABLES_H
