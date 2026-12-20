//===- LLVMCItaniumExceptions.h - Landing pads as C calls -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_PASS_LLVMC_ITANIUMEXCEPTIONS_H
#define NEVERD_LIB_BACKEND_C_PASS_LLVMC_ITANIUMEXCEPTIONS_H

#include "neverd/Common.h"

#include "llvm/ADT/StringRef.h"

#include <string>

namespace llvm {
class Function;
class raw_ostream;
} // namespace llvm

namespace neverd {
struct BinaryImage;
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
/// follow __gxx_personality_v0, or another personality whose rules
/// neverd_eh_invoke follows in C built for \p Target in \p Format
/// (cExceptionPersonalityProfile), makes each invoke a call of
/// neverd_eh_invoke with a thunk that makes the original call from the
/// arguments it is given and a constant that states the landing pad's
/// clauses, then a branch to the landing pad when it returns nonzero. The
/// landing pad reads the exception and the selector neverd_eh_invoke stored,
/// each resume calls _Unwind_Resume, and the function loses its personality,
/// which nothing it calls now consults. Nothing changes unless every one of
/// them can, and \p Why then says what could not.
ItaniumLowering lowerItaniumExceptions(llvm::Function &Function, Arch Target,
                                       BinaryFormat Format, std::string &Why,
                                       const BinaryImage *Image = nullptr);

/// Emit the native frame for a definition that retained DMD call sites.
void writeDmdFrame(const llvm::Function &Function, const BinaryImage *Image,
                   llvm::raw_ostream &OS);

/// Why the C of \p Function, built for \p Target in \p Format, cannot
/// enter its landing pads of a C++, C or Rust personality: the support
/// library has no neverd_eh_invoke for that target or that personality's
/// unwinder (cExceptionSupportGap). Empty where they lower or it has none.
std::string itaniumSupportGap(const llvm::Function &Function, Arch Target,
                              BinaryFormat Format);

/// Why a function language_eh_md::ItaniumUnloweredAttribute marks cannot run
/// as the original: the reason the attribute carries, as itaniumSupportGap
/// gives it, else ItaniumUnloweredReason.
std::string itaniumUnloweredReason(const llvm::Function &Function);

} // namespace neverd::llvmc

#endif
