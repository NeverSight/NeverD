//===- LLVMCPadValueSlots.h - Exception pad values in slots -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_PASS_LLVMC_PADVALUESLOTS_H
#define NEVERD_LIB_BACKEND_C_PASS_LLVMC_PADVALUESLOTS_H

#include "llvm/ADT/StringRef.h"

#include <optional>
#include <string>

namespace llvm {
class Function;
}

namespace neverd::llvmc {

/// The attribute a function of the source clone carries when
/// slotExceptionPadValues cannot give a pad value its slot: why.
inline constexpr llvm::StringLiteral PadValueRefusal =
    "neverd.llvmc.pad-value-refusal";

/// Operates on the source-only clone. Gives each PHI of a funclet pad block
/// of \p Function a volatile stack slot, as WinEH preparation does
/// before code generation: each edge into the pad stores its value where the
/// edge leaves, before the invoke that unwinds or the cleanup return, and
/// each use reads the slot. An edge that carries missing machine state stores
/// that it does, and only a use of it reports it. Nothing when every pad PHI
/// took a slot, or there is none; else why one cannot, and nothing changed.
std::optional<std::string> slotExceptionPadValues(llvm::Function &Function);

} // namespace neverd::llvmc

#endif
