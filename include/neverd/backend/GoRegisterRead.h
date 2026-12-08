//===- GoRegisterRead.h - Go's reserved register reads --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How code reads the current goroutine, which Go's internal ABI keeps in a
/// register of its own (R14, arm64's X28). LLVM reads it with inline assembly
/// and C with the same instruction, so both spellings live here, and LLVM C
/// knows the assembly LLVM was given. A closure's context, which the ABI
/// passes in RDX (X26), translated C keeps in the support library's goroutine
/// state instead (resources/c-support/neverd_go.h).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_GOREGISTERREAD_H
#define NEVERD_BACKEND_GOREGISTERREAD_H

#include "neverd/Common.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/StringRef.h"

#include <optional>
#include <string>

namespace neverd {

struct GoRegisterRead {
  /// LLVM's inline assembly, with the value as its one "=r" output.
  const char *LLVMAssembly;
  /// The same instruction as a GNU C asm template.
  const char *GnuAssembly;
  /// The C variable the read names its value.
  const char *Name;
};

/// The read of the register \p Id stands for on \p TheArch, when Go's
/// internal ABI reserves one there.
inline std::optional<GoRegisterRead> goRegisterRead(Intrinsic Id,
                                                    Arch TheArch) {
  if (TheArch != Arch::X64 && TheArch != Arch::AArch64)
    return std::nullopt;
  const bool X64 = TheArch == Arch::X64;
  if (Id == Intrinsic::GoCurrentGoroutine)
    return X64 ? GoRegisterRead{"movq %r14, $0", "movq %%r14, %0", "__g"}
               : GoRegisterRead{"mov $0, x28", "mov %0, x28", "__g"};
  return std::nullopt;
}

/// The Go register read whose LLVM inline assembly on \p TheArch is
/// \p Assembly.
inline std::optional<GoRegisterRead>
goRegisterReadOfAssembly(llvm::StringRef Assembly, Arch TheArch) {
  if (const auto Read = goRegisterRead(Intrinsic::GoCurrentGoroutine, TheArch);
      Read && Assembly == Read->LLVMAssembly)
    return Read;
  return std::nullopt;
}

/// C's read of the register: an expression of its 64 bits.
inline std::string goRegisterReadC(const GoRegisterRead &Read) {
  return std::string("({ uint64_t ") + Read.Name + "; __asm__ volatile(\"" +
         Read.GnuAssembly + "\" : \"=r\"(" + Read.Name + ")); " + Read.Name +
         "; })";
}

} // namespace neverd

#endif // NEVERD_BACKEND_GOREGISTERREAD_H
