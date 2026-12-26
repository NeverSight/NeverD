//===- SEHLocalUnwindProtocol.h - Saved-frame local unwinds ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A `return` or `goto` that leaves a Windows `__try` with a `__finally`
/// compiles to a call of the runtime's local unwind with this function's frame
/// and a target in it.  The compiler passes the frame as a reload of a slot
/// its prologue fills with the frame value: the saved-frame protocol.  This
/// certifies the calls that follow it, so LowToMed can replace each by the
/// termination-handler calls and the jump it makes.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_SEHLOCALUNWINDPROTOCOL_H
#define NEVERD_IR_LOW_SEHLOCALUNWINDPROTOCOL_H

#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace neverd {

struct BinaryImage;
struct TargetRegInfo;

/// What one architecture's local unwind convention fixes for a function whose
/// frame it can certify, as entry-relative stack addresses.
struct SEHLocalUnwindConvention {
  /// The runtime routine, by its import name without leading underscores.
  llvm::StringRef Routine;
  /// The stack pointer the prologue leaves for the body, as the unwind codes
  /// give it and the decoded prologue confirms.
  int64_t BodySP = 0;
  /// The frame the routine takes as its first argument for this function.
  int64_t TargetFrame = 0;
  /// The EstablisherFrame the runtime passes a filter or termination handler
  /// of this function.
  int64_t HandlerFrame = 0;
  /// Where the GS cookie's slot offset and the frame value its prologue
  /// masks the cookie with are taken from (`__GSHandlerCheckCommon`'s
  /// CookieFrameBase and CookieXorValue), for a frame the GS data does not
  /// realign.
  int64_t GSCookieFrame = 0;
  /// Bytes above a call's stack pointer the callee may write without the
  /// caller storing them first (the Win64 home area).
  uint64_t CalleeHomeBytes = 0;
  /// The runtime matches a scope by the return address of the call into it,
  /// not by the call instruction's own address.
  bool ControlPcIsReturnAddress = false;
  /// What the return register holds where the unwind resumes, when the
  /// routine fixes it.  Without it, a call qualifies only where the target
  /// writes the return register before anything reads it.
  std::optional<uint64_t> ResumeReturnValue;
  /// The runtime starts a filter or termination handler with the function's
  /// callee-saved registers as they were where it left the body (the dispatcher
  /// context's NonVolatileRegisters on ARM64 and ARM).
  bool HandlersSeeParentRegisters = false;
  /// The runtime passes the function's frame pointer, HandlerFrame, as the
  /// EstablisherFrame, rather than a stack address (ARM64).
  bool FramePointerIsHandlerFrame = false;
  /// A helper the prologue calls allocates and fills the GS cookie's slot,
  /// outside everything the function's own code writes.
  bool CookieInCallee = false;
};

/// One local unwind the protocol certifies: the runtime call, and where in
/// the function it resumes.
struct LowSEHLocalUnwind {
  va_t CallAddr = InvalidVA;
  int CallSeq = -1;
  /// The address the runtime matches the function's scopes against.
  va_t ControlPc = InvalidVA;
  va_t Target = InvalidVA;
  /// The EstablisherFrame the handlers receive, relative to the stack
  /// pointer the call runs on.
  int64_t HandlerFrameFromSP = 0;
  /// The register that holds that EstablisherFrame, when the runtime passes
  /// a register's value rather than a stack address.
  std::optional<uint64_t> HandlerFrameRegister;
  /// SEHLocalUnwindConvention::ResumeReturnValue.
  std::optional<uint64_t> ResumeReturnValue;
  /// The frame the call passes, relative to the entry stack pointer.
  int64_t TargetFrame = 0;
  /// No code but the certified calls names the target as a value: none of
  /// the function's other code, and none of its out-of-line filters and
  /// termination handlers or the ones nested in them, every one of which is
  /// in the bodies given (a finally that local-unwinds to the target names
  /// it).  Relocations are the caller's to check.
  bool OnlyExitsName = false;
};

/// What a function's termination handlers' own local unwinds of its frame name.
struct LowSEHHandlerUnwinds {
  /// By address in the function, the handlers that name it. Nothing but such
  /// calls does: a handler's own local unwind names its target for no other
  /// entry.
  std::map<va_t, std::set<va_t>> Targets;
  /// Each such handler that leaves by its local unwind on every way out, with
  /// the one target it names, when no row of the table guards that target.
  std::map<va_t, va_t> Resumes;
  /// SEHLocalUnwindConvention::ResumeReturnValue.
  std::optional<uint64_t> ResumeReturnValue;
};

/// A call of the routine that keeps its runtime form although the function's
/// frame certifies, and why.
struct LowSEHLocalUnwindRefusal {
  va_t CallAddr = InvalidVA;
  std::string Reason;
};

/// Whether \p Name, without its leading underscores, is a runtime local unwind
/// routine: `_local_unwind` or Windows ARM's `__jump_unwind`.
inline bool isLowSEHLocalUnwindRoutine(llvm::StringRef Name) {
  return Name == "local_unwind" || Name == "jump_unwind";
}

/// Whether a direct call of \p Target enters a runtime local unwind routine:
/// one a reviewed runtime provider exports, or the image's own, which its code
/// proves. A matching symbol alone is insufficient.
bool isLowSEHLocalUnwindCallee(const BinaryImage &Image, va_t Target);

/// Whether a direct call of \p Target enters an authenticated `setjmp` that
/// takes the calling function's EstablisherFrame after the jump buffer and
/// keeps it there, where only `longjmp` reads it, to unwind back to that
/// frame.
bool isLowSEHFrameCapture(const BinaryImage &Image, va_t Target);

/// Whether an operation of \p Opcode may raise an exception. Register
/// arithmetic, comparisons, copies, direct branches and the return do not.
bool opcodeMayRaise(NdOp Opcode);

/// Whether \p Function calls a runtime local unwind routine at all
/// (isLowSEHLocalUnwindCallee): the cheap test before any proof.
bool callsLowSEHLocalUnwind(const LowFunc &Function, const BinaryImage &Image);

/// The code addresses \p Function's local unwinds name on Windows ARM and
/// ARM64. Nothing else marks such an address as code there: a `movw`/`movt` or
/// `adrp` pair or a literal pool holds it, which is what the pipeline makes the
/// target's function start a block for.
std::set<va_t> collectLowSEHLocalUnwindTargets(const LowFunc &Function,
                                               const BinaryImage &Image,
                                               const TargetRegInfo &TRI);

/// Whether a termination handler of \p Function, among \p Bodies, calls one.
bool handlersCallLowSEHLocalUnwind(
    const LowFunc &Function, const BinaryImage &Image,
    const std::map<va_t, const LowFunc *> &Bodies);

/// \p Function's local unwind convention, from its architecture's frame rules
/// (per-architecture files), or why its frame does not fit them.
llvm::Expected<SEHLocalUnwindConvention>
sehLocalUnwindConvention(const LowFunc &Function, const TargetRegInfo &TRI,
                         size_t &WorkRemaining);

/// The calls of the authenticated local unwind import in \p Function that the
/// saved-frame protocol certifies.  A call qualifies when its target is an
/// exact code address that starts a block of the function, it runs on the
/// body's stack pointer, the target writes the result register before
/// anything reads it unless the convention fixes the value the routine
/// leaves there, and its frame is the convention's TargetFrame itself or an
/// exact reload of one frame slot that:
///  - every store the function makes to it fills with that TargetFrame;
///  - no store of the function at an unknown distance from the frame itself
///    or from the slot may reach;
///  - no callee may write as its home area;
///  - no out-of-line filter or termination handler of the function writes
///    through its EstablisherFrame, with every such handler's body in
///    \p Bodies.
/// The frame values the function computes may reach a callee or memory only
/// as pointers to other frame objects: its TargetFrame, its body stack
/// pointer and the slot's address reach only the slot itself, the runtime
/// (the local unwind, and setjmp, which keeps the frame in its jump buffer
/// for longjmp's unwind) and the handlers.  The GS cookie is the one other
/// place a frame value may go: the frame its GS data names, XORed with a value
/// of no frame, stored to the slot that data places, and read back only to be
/// XORed with the same frame, which leaves the cookie.  This trusts that only
/// in-bounds accesses reach a frame object, so a pointer to one, or an index
/// into one, never reaches the compiler's saved-frame slot, which only its own
/// prologue protocol writes.  An argument register a direct callee provably
/// never observes (\p Unread, the callee summaries' proof over complete
/// bodies, which never covers a result register) passes it nothing.  Neither
/// does one that a handler calls with but never puts a frame address in: that
/// register holds the frame the runtime passed the handler, or what a callee
/// left there.  Any other callee may read all its argument registers.  The
/// function's roots and, where the convention says so, its handlers start with
/// the callee-saved registers the body holds where it may leave for them on the
/// body's stack pointer, which every such place inside a protected range must
/// run on.  Any other shape refuses the function, and its calls keep their
/// runtime form.  A call the conditions on the call itself exclude keeps its
/// runtime form as well, with its reason in \p Refused when given.
/// \p Handlers, when given, receives what the function's out-of-line
/// termination handlers pass the routine with this frame.
llvm::Expected<std::vector<LowSEHLocalUnwind>> certifyLowSEHLocalUnwinds(
    const LowFunc &Function, const BinaryImage &Image, const TargetRegInfo &TRI,
    const std::map<va_t, const LowFunc *> &Bodies, size_t &WorkRemaining,
    const std::map<va_t, GPRFamilyMask> *Unread = nullptr,
    std::vector<LowSEHLocalUnwindRefusal> *Refused = nullptr,
    LowSEHHandlerUnwinds *Handlers = nullptr);

} // namespace neverd

#endif // NEVERD_IR_LOW_SEHLOCALUNWINDPROTOCOL_H
