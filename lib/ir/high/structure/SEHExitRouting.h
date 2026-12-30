//===- SEHExitRouting.h - Ways out past a filled clause ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// C runs a filled `__finally` for every way out of its `__try`, and reads a
/// jump out of it as an abnormal termination.  A way out on which the machine
/// runs no handler leaves the `__try` normally instead, says where it goes, and
/// goes on from there after it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_STRUCTURE_SEHEXITROUTING_H
#define NEVERD_IR_HIGH_STRUCTURE_SEHEXITROUTING_H

#include "SEHFinallyBodiesDetail.h"

#include <cstdint>
#include <optional>
#include <set>
#include <vector>

namespace neverd::seh_finally {

/// Takes the ways out of one function's `__try`s around their filled clauses.
class ExitRouting {
public:
  /// \p Names and \p Labels are the function's, for what a way out adds, and
  /// \p Exits its local unwinds.
  ExitRouting(FuncletNames &Names, std::set<va_t> &Labels, UnwindExits &Exits,
              Arch TargetArch)
      : Names(Names), Labels(Labels), Exits(Exits), TargetArch(TargetArch) {}

  /// C runs a filled clause for a jump out of its `__try`, and reads it as an
  /// abnormal termination, where the machine leaves without running the
  /// handler: each such jump says where it goes, leaves the try normally, and
  /// is made after it.  So is a `return` for which the clause runs, but whose
  /// value the machine reads after that.  \p Stranded are those jumps of the
  /// try \p List[\p I], which \p Continuation follows.  Where there are any,
  /// one statement goes before the try, and the jumps after it.
  void route(std::vector<HighStmt> &List, size_t I,
             const std::set<va_t> &Continuation,
             const std::vector<HighStmt *> &Stranded);

  /// Whether \p S goes on with an exit that left the `__try` before it.
  bool passesOn(const HighStmt &S) const;

  /// Settles the codes in \p Body, the function's, once every jump is routed.
  void finish(std::vector<HighStmt> &Body) const;

  /// Whether \p S is a `return` that reads its value where a handler that runs
  /// before it may have written.
  static bool returnsWhatHandlersMaySet(const HighStmt &S);

private:
  FuncletNames &Names;
  std::set<va_t> &Labels;
  UnwindExits &Exits;
  Arch TargetArch;
  /// What says which jump left a try, and the codes it took.
  std::optional<MedVar> Flag;
  uint64_t Codes = 0;
};

/// Whether the clause of \p Try does not do the same for a jump out of the
/// `__try`, which C reads as an abnormal termination, as for a normal way out:
/// it holds what only an unwind runs, or asks which it was.
bool tellsWaysOutApart(const HighStmt &Try);

/// Has every way out of a `__try` in \p Func whose clause tells them apart
/// leave it normally, but for the local unwinds: those of a frame whose
/// handlers are its own code (HighStmt::AbnormalExit).
void routeNormalExits(HighFunc &Func, Arch TargetArch);

} // namespace neverd::seh_finally

#endif // NEVERD_IR_HIGH_STRUCTURE_SEHEXITROUTING_H
