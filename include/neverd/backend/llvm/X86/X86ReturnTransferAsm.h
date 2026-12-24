//===- X86ReturnTransferAsm.h - A RET's jump to its word ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The inline-assembly jump an x86 RET that pops a word other than the
/// caller's return address lowers to (Intrinsic::X86ReturnTransfer), and
/// that x64 code going on in a hybrid image's ARM64EC code takes.  The LLVM
/// route carries the jump's note in the assembly's comment, which the C
/// writer reads back.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_X86_X86RETURNTRANSFERASM_H
#define NEVERD_BACKEND_LLVM_X86_X86RETURNTRANSFERASM_H

#include "neverd/Common.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd {

/// The jump in LLVM's operand syntax, for AT&T and Intel alike.
inline constexpr char X86ReturnTransferJump[] = "jmp {*$0|$0}";
inline constexpr char X86ReturnTransferConstraints[] = "r,~{memory}";
inline constexpr char X86ReturnTransferComment[] = "\n\t# ";

/// What the RET at \p Address does: it pops its target \p Offset bytes from
/// the caller's return address, below it where \p Offset is negative, or
/// from the return address's own slot, which the function wrote over.
inline std::string x86ReturnTransferNote(va_t Address, int64_t Offset) {
  const std::string Ret = "x86 ret at 0x" + llvm::utohexstr(Address);
  if (!Offset)
    return Ret + " pops a target this function wrote over the caller's "
                 "return address";
  const uint64_t Distance = Offset < 0 ? 0 - static_cast<uint64_t>(Offset)
                                       : static_cast<uint64_t>(Offset);
  return Ret + " pops its target " + std::to_string(Distance) +
         (Offset < 0 ? " bytes below" : " bytes above") +
         " the caller's return address";
}

/// What x64 code at \p Address does where its path goes on at \p Target, in
/// a hybrid image's ARM64EC code: an x64 thunk leads there to the function
/// it stands for, which the image's AArch64 view reads. The same jump
/// carries it.
inline std::string x86HybridTransferNote(va_t Address, va_t Target) {
  return "x64 code at 0x" + llvm::utohexstr(Address) + " goes on at 0x" +
         llvm::utohexstr(Target) +
         ", in the image's ARM64EC code, which its AArch64 view reads";
}

/// The LLVM inline assembly of the jump, with \p Note as its comment.
inline std::string x86ReturnTransferAssembly(llvm::StringRef Note) {
  return std::string(X86ReturnTransferJump) + X86ReturnTransferComment +
         Note.str();
}

/// The note of an assembly x86ReturnTransferAssembly wrote, else none.
inline std::optional<std::string>
x86ReturnTransferNoteOf(llvm::StringRef Assembly) {
  if (!Assembly.consume_front(X86ReturnTransferJump) ||
      !Assembly.consume_front(X86ReturnTransferComment) || Assembly.empty() ||
      Assembly.contains('\n'))
    return std::nullopt;
  return Assembly.str();
}

} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_X86_X86RETURNTRANSFERASM_H
