//===- GoRuntimeEntries.h - Go runtime entries C states ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The Go runtime entries whose effects translated C states through the
/// support library's Go routines (resources/c-support/neverd_go.h): which
/// entry a call names, what it takes and whether it returns. The analysis of
/// a Go function's defer, panic and recover flow (MedGoSourceFlow.h) and
/// both C views read this one table; the routines' names are the C views'
/// (backend/GoSupportRoutines.h).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_GORUNTIMEENTRIES_H
#define NEVERD_IR_GORUNTIMEENTRIES_H

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>

namespace neverd {

/// Runtime entries checked during translation, including calls that stay
/// in the program because they update its own memory.
enum class GoSupportCall : uint8_t {
  /// runtime.gopanic(e any): neverd_go_panic(type, data).
  Panic,
  /// runtime.gorecover() any, and gorecover(argp uintptr) any before Go
  /// 1.26: neverd_go_recover(eligible, data), with the claim the calling
  /// function made on its entry; it returns the value's type word, the one
  /// register a call's result holds here.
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
  /// runtime.gcWriteBarrier, gcWriteBarrier1 to 8 and the x86-64 storing
  /// variants gcWriteBarrierCX to gcWriteBarrierR9, which code calls only
  /// while runtime.writeBarrier is enabled: neverd_go_write_barrier() in
  /// register-ABI modules. Stack-ABI code retains a proven storing call.
  WriteBarrier,
  /// runtime.deferconvert(d *_defer) converts a range function's defer
  /// list. Keep the original call, including any returned list head.
  DeferConvert,
};

/// Where a `_defer` record holds the function value it defers on a 64-bit
/// target, Go 1.14 and later (src/runtime/runtime2.go: heap and rangefunc,
/// then sp, pc and fn), which runtime.deferprocStack's record carries.
inline constexpr uint64_t GoDeferFunctionOffset = 24;

/// On 64-bit Go 1.14 through 1.16, the compiler appends a deferred call's
/// argument frame after _defer's last word, framepc (src/runtime/runtime2.go).
inline constexpr int64_t GoLegacyDeferArgumentsOffset = 72;

/// Where a goroutine (`runtime.g`) holds its innermost panic, `_panic`, on a
/// 64-bit target: past its stack's bounds and its two stack guards
/// (src/runtime/runtime2.go). A compiler wrapper of Go 1.25 and earlier
/// reads it on entry (elideGoWrapperPanicHandOff).
inline constexpr uint64_t GoGoroutinePanicOffset = 32;

/// Whether the replacement for \p Call ends its caller's path.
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

/// The call contract for the Go runtime entry \p Name, if any.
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
  if (Name == "deferconvert")
    return GoSupportCall::DeferConvert;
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
  // The x86-64 runtime enters its storing barrier through a
  // wrapper for each register that may hold the value written, which swaps
  // it into AX (src/runtime/asm_amd64.s: gcWriteBarrierCX).
  const auto RegisterVariant = [&](llvm::StringRef Family) {
    llvm::StringRef Rest = Name;
    if (!Rest.consume_front(Family))
      return false;
    for (const llvm::StringRef Register :
         {"CX", "DX", "BX", "BP", "SI", "R8", "R9"})
      if (Rest == Register)
        return true;
    return false;
  };
  if (Name == "gcWriteBarrier" || SizeClass("gcWriteBarrier") ||
      RegisterVariant("gcWriteBarrier"))
    return GoSupportCall::WriteBarrier;
  return std::nullopt;
}

/// In a stack-ABI module the recorded frame includes both the arguments and
/// the results. The C call consumes the former and returns the latter.
struct GoStackRoutine {
  unsigned Arguments;
  unsigned Results;
  unsigned DummyWords = 0;
};

inline std::optional<GoStackRoutine> goStackRoutine(GoSupportCall Call) {
  switch (Call) {
  case GoSupportCall::Panic:
  case GoSupportCall::Throw:
    return GoStackRoutine{2, 0};
  case GoSupportCall::Recover:
    return GoStackRoutine{1, 2};
  case GoSupportCall::Goexit:
    return GoStackRoutine{0, 0};
  case GoSupportCall::NewObject:
    return GoStackRoutine{1, 1};
  case GoSupportCall::Malloc:
    return GoStackRoutine{3, 1};
  case GoSupportCall::DeferProc:
    // Only size and fn belong to this frame. The deferred function's
    // argument words follow, and the registration status is in a register.
    return GoStackRoutine{2, 0};
  case GoSupportCall::DeferProcStack:
    return GoStackRoutine{1, 0};
  case GoSupportCall::DeferReturn:
    // The runtime uses the address of a dummy uintptr to find the frame.
    // Its value is neither an argument to the C routine nor a result.
    return GoStackRoutine{0, 0, 1};
  case GoSupportCall::WriteBarrier:
  case GoSupportCall::DeferConvert:
    return std::nullopt;
  }
  return std::nullopt;
}

/// Check these calls alongside the support calls but leave the actual
/// calls intact. A storing barrier updates the collector and memory.
/// A list conversion updates an explicit record owned by the program.
inline bool goKeepsRuntimeCall(GoSupportCall Call, bool StackArguments) {
  return StackArguments ? Call == GoSupportCall::WriteBarrier
                        : Call == GoSupportCall::DeferConvert;
}

/// Check the number of arguments against the stack or register ABI.
/// In the register ABI an interface value and a string take two registers
/// each. An allocation's size, type and zeroing take three.
/// runtime.gorecover takes none from Go 1.26 on; before, it takes
/// the argument pointer of its caller (`gorecover(argp uintptr)`), which the
/// runtime compares with the deferred call's to decide whether the caller
/// may recover. The support library decides that by the caller's claim
/// (neverd_go_claim) instead, so C passes neither. A retained storing barrier
/// passes the address and the value. A register-ABI write barrier passes
/// any: a buffer barrier passes the bytes it wants in the register it
/// returns them in, which a call may or may not list.
inline bool goSupportCallPasses(GoSupportCall Call, unsigned Count,
                                bool StackArguments = false,
                                unsigned TrailingWords = 0) {
  if (StackArguments) {
    if (goKeepsRuntimeCall(Call, StackArguments))
      return Count == 2;
    const auto Layout = goStackRoutine(Call);
    // A resolved prototype may list only the fixed words. When the
    // trailing frame is present, it must match the entire saved call.
    return Layout &&
           (Count == Layout->Arguments ||
            (Call == GoSupportCall::DeferProc && Count > Layout->Arguments &&
             Count - Layout->Arguments == TrailingWords));
  }
  switch (Call) {
  case GoSupportCall::Panic:
  case GoSupportCall::Throw:
    return Count == 2;
  case GoSupportCall::DeferProc:
  case GoSupportCall::DeferProcStack:
  case GoSupportCall::DeferConvert:
  case GoSupportCall::NewObject:
    return Count == 1;
  case GoSupportCall::Recover:
    return Count <= 1;
  case GoSupportCall::DeferReturn:
  case GoSupportCall::Goexit:
    return Count == 0;
  case GoSupportCall::Malloc:
    return Count == 3;
  case GoSupportCall::WriteBarrier:
    return true;
  }
  return false;
}

} // namespace neverd

#endif // NEVERD_IR_GORUNTIMEENTRIES_H
