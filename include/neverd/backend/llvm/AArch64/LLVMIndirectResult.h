//===- LLVMIndirectResult.h - AArch64 result storage in X8 ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// AArch64 hands a callee the storage for a result it returns in memory in
/// X8, the indirect result location register, which a translated function
/// takes as its last parameter (detectIndirectResultParam) and a call passes
/// as its last argument (MedCallInfo::IndirectResultArgument). C passes X8
/// only for a record wider than two registers, so source C states both ends
/// as native code does: a call of code that is not such a function's body
/// goes through a neverd_aarch64_call_with_result bridge, which
/// LLVM C prints for each call this module marks
/// (AArch64ResultStorageC.h), and such a function's symbol names a native
/// entry that moves X8 to the parameter and branches to the body.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_AARCH64_LLVMINDIRECTRESULT_H
#define NEVERD_BACKEND_LLVM_AARCH64_LLVMINDIRECTRESULT_H

#include "llvm/IR/Function.h"
#include "llvm/IR/InstrTypes.h"

#include <string>
#include <vector>

namespace llvm {
class Module;
} // namespace llvm

namespace neverd {

/// The function attribute the emitter gives a function whose last parameter
/// is its result storage in X8: that parameter's index.
inline constexpr char kAArch64IndirectResultParam[] =
    "neverd.aarch64.indirect-result-param";
/// The call-site attribute the emitter gives a call whose last argument is
/// the result storage it passes in X8. An attribute, unlike metadata, stays
/// with a call that optimization merges or moves.
inline constexpr char kAArch64IndirectResultCall[] =
    "neverd.aarch64.indirect-result-call";
/// The function attribute of a native entry: the integer register its body
/// takes the storage in, and the body's name, as "<register>:<body>".
inline constexpr char kAArch64IndirectResultEntry[] =
    "neverd.aarch64.indirect-result-entry";
/// The full eight-word bridge (resources/c-support/neverd_abi.h).
inline constexpr char kAArch64CallWithResult[] =
    "neverd_aarch64_call_with_result";
/// What a body's name begins with.
inline constexpr char kAArch64IndirectResultBodyPrefix[] = "neverd_x8_body_";
/// The integer arguments the support routine passes on, in X0 to X7: its
/// callee and the storage arrive in X0 and X1, it moves each argument two
/// registers down and loads only supplied stack words
/// (AArch64ResultStorageC.h).
inline constexpr unsigned kAArch64CallWithResultIntegerArguments = 8;

/// A function whose result storage in X8 has no C form, and why: the name
/// it was emitted under.
struct AArch64IndirectResultRefusal {
  std::string Function;
  std::string Reason;
};

/// Make the AArch64 module \p M take result storage in X8 as native code
/// does, for source C. Each function marked kAArch64IndirectResultParam gives
/// its name, linkage and every use but a direct call to a native entry, a
/// naked function marked kAArch64IndirectResultEntry, and keeps a name of its
/// own. Past X7 the numeric field is the total integer word count; only
/// fixed scalar signatures with full-width stack words can append storage.
/// Other unsupported layouts remain unchanged and are listed in the result.
std::vector<AArch64IndirectResultRefusal>
stateAArch64IndirectResults(llvm::Module &M);

/// Whether \p Call hands its callee result storage in X8 through the support
/// routine: it is marked kAArch64IndirectResultCall and calls no body of
/// this module directly. The C writers read it, so it lives here.
inline bool callsThroughAArch64ResultRoutine(const llvm::CallBase &Call) {
  if (!Call.getAttributes().hasFnAttr(kAArch64IndirectResultCall))
    return false;
  const auto *Callee = llvm::dyn_cast<llvm::Function>(
      Call.getCalledOperand()->stripPointerCasts());
  return !Callee || Callee->isDeclaration() ||
         !Callee->getName().starts_with(kAArch64IndirectResultBodyPrefix);
}

} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_AARCH64_LLVMINDIRECTRESULT_H
