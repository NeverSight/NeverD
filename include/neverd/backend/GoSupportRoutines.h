//===- GoSupportRoutines.h - Go runtime entries in translated C -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The Go runtime entries whose effects translated C states through the
/// support library's Go routines (resources/c-support/neverd_go.h), and how a
/// call hands each routine what the entry takes. Both C views lower a call so
/// from this one table.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_GOSUPPORTROUTINES_H
#define NEVERD_BACKEND_GOSUPPORTROUTINES_H

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {

/// What translated C calls in place of a Go runtime entry.
enum class GoSupportCall : uint8_t {
  /// runtime.gopanic(e any): neverd_go_panic(type, data).
  Panic,
  /// runtime.gorecover() any: neverd_go_recover(eligible, data), with the
  /// claim the calling function made on its entry; it returns the value's
  /// type word, the one register a call's result holds here.
  Recover,
  /// runtime.deferproc(fn func()): neverd_go_deferproc(frame, fn).
  DeferProc,
  /// runtime.deferprocStack(d *_defer): neverd_go_deferproc(frame, d.fn),
  /// the word at GoDeferFunctionOffset of the record.
  DeferProcStack,
  /// runtime.deferreturn(): neverd_go_deferreturn(frame).
  DeferReturn,
  /// runtime.Goexit(): neverd_go_goexit().
  Goexit,
  /// runtime.throw(s string) and runtime.fatal(s string):
  /// neverd_go_throw(s.ptr, s.len).
  Throw,
  /// runtime.newobject(typ *_type): neverd_go_newobject(typ).
  NewObject,
  /// runtime.mallocgc(size, typ, needzero) and the allocators Go's compiler
  /// calls by size class with the same arguments:
  /// neverd_go_malloc(size, typ, needzero).
  Malloc,
  /// runtime.gcWriteBarrier and gcWriteBarrier1 to 8, which code calls only
  /// while runtime.writeBarrier is enabled: neverd_go_write_barrier().
  WriteBarrier,
};

/// Where a `_defer` record holds the function value it defers on a 64-bit
/// target, Go 1.14 and later (src/runtime/runtime2.go: heap and rangefunc,
/// then sp, pc and fn), which runtime.deferprocStack's record carries.
inline constexpr uint64_t GoDeferFunctionOffset = 24;

/// The attribute a Go function's LLVM IR carries when emitSourceGo cannot
/// state its defer, panic or recover flow through the support library: why.
/// Its C keeps the readable form, marked analysis-only with the reason.
inline constexpr llvm::StringLiteral GoSourceRefusalAttribute =
    "neverd.go.source-refusal";

/// The support routine \p Call names.
inline const char *goSupportRoutine(GoSupportCall Call) {
  switch (Call) {
  case GoSupportCall::Panic:
    return "neverd_go_panic";
  case GoSupportCall::Recover:
    return "neverd_go_recover";
  case GoSupportCall::DeferProc:
  case GoSupportCall::DeferProcStack:
    return "neverd_go_deferproc";
  case GoSupportCall::DeferReturn:
    return "neverd_go_deferreturn";
  case GoSupportCall::Goexit:
    return "neverd_go_goexit";
  case GoSupportCall::Throw:
    return "neverd_go_throw";
  case GoSupportCall::NewObject:
    return "neverd_go_newobject";
  case GoSupportCall::Malloc:
    return "neverd_go_malloc";
  case GoSupportCall::WriteBarrier:
    return "neverd_go_write_barrier";
  }
  return nullptr;
}

/// Whether \p Call ends its caller's path: the routine never returns.
inline bool goSupportCallEnds(GoSupportCall Call) {
  return Call == GoSupportCall::Panic || Call == GoSupportCall::Goexit ||
         Call == GoSupportCall::Throw || Call == GoSupportCall::WriteBarrier;
}

/// Whether \p Call takes the activation of the function that makes it.
inline bool goSupportCallTakesFrame(GoSupportCall Call) {
  return Call == GoSupportCall::DeferProc ||
         Call == GoSupportCall::DeferProcStack ||
         Call == GoSupportCall::DeferReturn;
}

/// The support routine translated C calls in place of the Go runtime entry
/// \p Name (`runtime.gopanic`), if any.
inline std::optional<GoSupportCall> goSupportCallFor(llvm::StringRef Name) {
  if (!Name.consume_front("runtime."))
    return std::nullopt;
  if (Name == "gopanic")
    return GoSupportCall::Panic;
  if (Name == "gorecover")
    return GoSupportCall::Recover;
  if (Name == "deferproc")
    return GoSupportCall::DeferProc;
  if (Name == "deferprocStack")
    return GoSupportCall::DeferProcStack;
  if (Name == "deferreturn")
    return GoSupportCall::DeferReturn;
  if (Name == "Goexit")
    return GoSupportCall::Goexit;
  if (Name == "throw" || Name == "fatal")
    return GoSupportCall::Throw;
  if (Name == "newobject")
    return GoSupportCall::NewObject;
  // The size classes of Go 1.26's generated allocators
  // (src/runtime/malloc_generated.go) end in their class number.
  const auto SizeClass = [&](llvm::StringRef Family) {
    llvm::StringRef Rest = Name;
    return Rest.consume_front(Family) && !Rest.empty() &&
           Rest.find_first_not_of("0123456789") == llvm::StringRef::npos;
  };
  if (Name == "mallocgc" || SizeClass("mallocgcSmallScanNoHeaderSC") ||
      SizeClass("mallocgcSmallNoScanSC") || SizeClass("mallocgcTinySC"))
    return GoSupportCall::Malloc;
  if (Name == "gcWriteBarrier" || SizeClass("gcWriteBarrier"))
    return GoSupportCall::WriteBarrier;
  return std::nullopt;
}

/// Every routine of neverd_go.h translated C calls: a closure's context, a
/// deferring function's activation and claim, and the runtime entries'.
/// A unit that calls one names the Go files in its neverd.support note.
inline std::vector<llvm::StringRef> goSupportRoutineNames() {
  std::vector<llvm::StringRef> Names = {
      "neverd_go_get_context", "neverd_go_set_context", "neverd_go_enter",
      "neverd_go_resume",      "neverd_go_leave",       "neverd_go_claim",
      "neverd_go_wrap"};
  for (const GoSupportCall Call :
       {GoSupportCall::Panic, GoSupportCall::Recover, GoSupportCall::DeferProc,
        GoSupportCall::DeferReturn, GoSupportCall::Goexit, GoSupportCall::Throw,
        GoSupportCall::NewObject, GoSupportCall::Malloc,
        GoSupportCall::WriteBarrier})
    Names.push_back(goSupportRoutine(Call));
  return Names;
}

} // namespace neverd

#endif // NEVERD_BACKEND_GOSUPPORTROUTINES_H
