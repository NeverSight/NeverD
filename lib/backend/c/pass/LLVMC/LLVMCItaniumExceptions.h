//===- LLVMCItaniumExceptions.h - Landing pads as C calls -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_PASS_LLVMC_ITANIUMEXCEPTIONS_H
#define NEVERD_LIB_BACKEND_C_PASS_LLVMC_ITANIUMEXCEPTIONS_H

#include "llvm/ADT/StringRef.h"

#include <string>

namespace llvm {
class Function;
}

namespace neverd::llvmc {

/// The attribute a function of the source clone carries when
/// lowerItaniumExceptions cannot state its C++ exception flow in C: why.
inline constexpr llvm::StringLiteral ItaniumExceptionRefusal =
    "neverd.llvmc.itanium-eh-refusal";

/// Why the C of a function the lifter marked with
/// language_eh_md::ItaniumUnloweredAttribute cannot run as the original: its
/// body keeps no handler, so every exception would pass it.
inline constexpr llvm::StringLiteral ItaniumUnloweredReason =
    "C++ exception flow has no C form: its landing pads did not lower";

/// The support routine translated C calls for a call that may unwind into
/// a landing pad (resources/c-support/neverd_eh.h).
inline constexpr llvm::StringLiteral ItaniumInvokeRoutine = "neverd_eh_invoke";

enum class ItaniumLowering {
  /// The function has no landing pad of __gxx_personality_v0 the lifter
  /// recovered (language_eh_md::ItaniumAttachment): unchanged.
  None,
  /// Every invoke, landing pad and resume is now an ordinary call or load.
  Lowered,
  /// Unchanged, with the reason in the refusal string.
  Refused,
};

/// Operates on the source-only clone. For a function whose landing pads
/// follow __gxx_personality_v0, makes each invoke a call of
/// neverd_eh_invoke with a thunk that makes the original call from the
/// arguments it is given and a constant that states the landing pad's
/// clauses, then a branch to the landing pad when it returns nonzero. The
/// landing pad reads the exception and the selector neverd_eh_invoke stored,
/// each resume calls _Unwind_Resume, and the function loses its personality,
/// which nothing it calls now consults. Nothing changes unless every one of
/// them can, and \p Why then says what could not.
ItaniumLowering lowerItaniumExceptions(llvm::Function &Function,
                                       std::string &Why);

} // namespace neverd::llvmc

#endif
