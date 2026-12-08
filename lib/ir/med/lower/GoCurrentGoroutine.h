//===- GoCurrentGoroutine.h - The goroutine Go code runs on ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read the goroutine and closure context registers of Go's internal ABI as
/// the values they hold.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_GOCURRENTGOROUTINE_H
#define NEVERD_LIB_IR_MED_LOWER_GOCURRENTGOROUTINE_H

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>

namespace neverd {
struct MedFunc;

/// Give every read of the goroutine register \p Register in \p Func, a
/// function in SSA form that Go's compiler compiled for its internal ABI, the
/// goroutine the register holds (Intrinsic::GoCurrentGoroutine).  The
/// compiler keeps the current goroutine there ("R14 | Current goroutine |
/// Same | Same" in abi-internal.md, R28 on arm64) and never writes it, so a
/// read at the entry reads the current goroutine, and so does a read after a
/// call, which may have changed the goroutine (`needm` installs another).
/// The incoming value and each call's clobber of the register that something
/// reads become such a read: one after the entry's copies, and one just after
/// the call.  Dead code elimination drops one nothing comes to use.
void defineGoCurrentGoroutine(MedFunc &Func, uint64_t Register);

/// Whether \p Func, in SSA form, addresses memory through \p Register as it
/// was entered: a load or a store whose address is that value, or a constant
/// away from it.  Assembly Go code enters holds the goroutine there and reads
/// its fields so (`MOVQ BX, (g_sched+gobuf_pc)(R14)`); assembly the platform
/// enters only saves the register for its caller.
bool addressesThroughEntryRegister(const MedFunc &Func, uint64_t Register);

/// Give the incoming value of the closure context register \p Register in
/// \p Func, a function in SSA form that Go's compiler compiled for its
/// internal ABI, the context its caller passed (Intrinsic::GoClosureContext):
/// a call through a func value passes the value's address there ("RDX |
/// Closure context pointer" in abi-internal.md, R26 on arm64), and a closure
/// reads what it captured through it.  A call clobbers the register, so only
/// the read at the entry reads the context.
void defineGoClosureContext(MedFunc &Func, uint64_t Register);

/// Give each call of \p Func, a function in SSA form that Go's compiler
/// compiled, that takes a closure context the context it passes: the value of
/// the context register \p Register that every path to the call last set
/// with no call since, which no argument takes (abi-internal.md).  Go's
/// compiler sets it at a defer statement for the deferred call at the
/// function's exit, blocks later.  A call through a func value,
/// whose target is the word that value addresses, takes it, and so does a
/// direct call of a function \p CalleeTakesContext names; the compiler also
/// uses RDX for other values, as the pointer a write barrier stores.  The
/// context passes through Intrinsic::GoSetClosureContext just before the
/// call, as C keeps it in the goroutine's state
/// (resources/c-support/neverd_go.h).
void passGoClosureContexts(MedFunc &Func, uint64_t Register,
                           llvm::function_ref<bool(va_t)> CalleeTakesContext);
} // namespace neverd

#endif // NEVERD_LIB_IR_MED_LOWER_GOCURRENTGOROUTINE_H
