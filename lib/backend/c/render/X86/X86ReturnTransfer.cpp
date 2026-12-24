//===- X86ReturnTransfer.cpp - A RET's jump to its word in C --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared HighC and LLVM C rendering of an x86 RET that pops a word other
/// than the caller's return address, and of x64 code that goes on in a
/// hybrid image's ARM64EC code.
//===----------------------------------------------------------------------===//

#include "X86ReturnTransfer.h"

#include "neverd/backend/llvm/X86/X86ReturnTransferAsm.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"

#include <stdexcept>

namespace neverd {

namespace {

std::string renderJump(llvm::StringRef Note, const std::string &Target) {
  return "/* " + Note.str() +
         " */\n__asm__ volatile(\"jmp {*%0|%0}\" : : " + "\"r\"((uintptr_t)(" +
         Target + ")) : \"memory\");\n";
}

} // namespace

std::string renderX86ReturnTransfer(va_t Address, int64_t Offset,
                                    const std::string &Target) {
  return renderJump(x86ReturnTransferNote(Address, Offset), Target);
}

std::string renderX86HybridTransfer(va_t Address, va_t Target) {
  return renderJump(x86HybridTransferNote(Address, Target),
                    "0x" + llvm::utohexstr(Target));
}

std::optional<std::string>
renderX86ReturnTransferCall(Arch A, const llvm::CallInst &Call,
                            const std::vector<std::string> &Arguments) {
  const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if (!Asm || (A != Arch::X86 && A != Arch::X64))
    return std::nullopt;
  const std::optional<std::string> Note =
      x86ReturnTransferNoteOf(Asm->getAsmString());
  if (!Note)
    return std::nullopt;
  if (Asm->getConstraintString() != X86ReturnTransferConstraints ||
      !Asm->hasSideEffects() || Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
      Call.arg_size() != 1 || !Call.getType()->isVoidTy() ||
      Arguments.size() != 1)
    throw std::invalid_argument("invalid x86 return transfer");
  return renderJump(*Note, Arguments.front());
}

} // namespace neverd
