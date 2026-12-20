//===- MedGoSourceFlow.h - Go defer, panic and recover as C -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// What C states of a Go function's defer, panic and recover flow through
/// the support library's Go routines (resources/c-support/neverd_go.h), as
/// the function's MedIR and its record say, decided once for both C views:
/// LLVM C reads it as it emits the function (emitSourceGo), HighC from the
/// HighIR function MedToHigh gives it (HighFunc::GoSource). Each view adds
/// only what its own form can or cannot say.

#ifndef NEVERD_IR_MED_MEDGOSOURCEFLOW_H
#define NEVERD_IR_MED_MEDGOSOURCEFLOW_H

#include "neverd/Common.h"
#include "neverd/ir/GoRuntimeEntries.h"
#include "neverd/ir/med/MedIR.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
struct BinaryImage;

/// A deferred call with an immutable function value in a pre-register
/// ABI image. Arguments are whole words, in call order, saved at offsets
/// from the deferring function's entry stack pointer.
struct GoSavedCall {
  /// The two word operands of neverd_go_bind_defer.
  static constexpr unsigned MaxWords = 2;
  va_t Closure = InvalidVA;
  va_t Entry = InvalidVA;
  std::vector<int64_t> Arguments;
};

/// A stack-ABI call whose arguments must be copied at registration.
/// These slots hold the byte count and function value at this call site.
struct GoRegisteredCall {
  GoSavedCall Saved;
  int64_t SizeSlot = 0;
  int64_t ClosureSlot = 0;
};

/// A Go function's defer, panic and recover flow, as C states it.
struct GoSourceFlow {
  /// Why C cannot state the flow; empty where it can. The view then keeps
  /// the function's readable form and marks it analysis-only with this.
  std::string Refusal;
  /// Whether the function defers: its record names its deferreturn call.
  bool Defers = false;
  /// Whether it calls recover(): it claims, on entry, the deferred call it
  /// is.
  bool Recovers = false;
  /// Whether it is a wrapper the toolchain generated
  /// (GoModuleInfo::WrapperEntries): it hands its claim to what it calls.
  bool Wrapper = false;
  /// Runtime entries by call instruction address. Each view checks the
  /// final arguments, including for calls retained by goKeepsRuntimeCall.
  std::map<va_t, GoSupportCall> Calls;
  /// Where a function that defers resumes after a recovery: the first
  /// instruction of its deferreturn path (GoFunctionEH::DeferReturnOffset).
  va_t DeferReturn = InvalidVA;
  /// The MedIR block that begins that path.
  int DeferReturnBlock = -1;
  /// Whether the normal path ends in that path too, as with registered
  /// deferred calls.
  bool Shared = false;
  /// Where the open-coded deferred calls' bits and closure slots lie, as
  /// offsets from the entry stack pointer: Go 1.22's contiguous layout below
  /// varp, the saved frame pointer's word below the return address.
  std::optional<int64_t> OpenBits, OpenSlots;
  /// Where Go through 1.21 keeps each open-coded deferred call's closure in
  /// a slot of its own, bit k's at OpenSlotList[k], from the entry stack
  /// pointer: empty where OpenSlots names the slots' run.
  std::vector<int64_t> OpenSlotList;
  /// One binding per bit, in the same order as OpenSlotList. Empty for
  /// layouts where the runtime invokes argumentless closures directly.
  std::vector<GoSavedCall> SavedCalls;
  /// Static descriptions keyed by registration instruction, including
  /// instructions executed multiple times with different argument values.
  std::map<va_t, GoRegisteredCall> RegisteredCalls;
  /// What the deferreturn path reads of the body's values, each the entry
  /// stack pointer plus an offset: runtime.recovery resumes the frame on its
  /// own stack pointer, and the addresses in it follow from that. A view
  /// that keeps such a value where the body sets it after the activation's
  /// setjmp sets it again where a recovery enters.
  std::vector<std::pair<MedVar, int64_t>> Seeds;
};

/// The runtime calls, defers and wrapper behavior of \p Func in \p Img.
/// A flow the C support library cannot represent carries a refusal. There
/// is no flow for functions outside Go or without relevant operations.
std::optional<GoSourceFlow> goSourceFlow(const MedFunc &Func,
                                         const BinaryImage &Img);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDGOSOURCEFLOW_H
