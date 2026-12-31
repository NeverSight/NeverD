//===- X64GuestEntryAsm.h - Native guest input captures -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_X86_X64GUESTENTRYASM_H
#define NEVERD_BACKEND_LLVM_X86_X64GUESTENTRYASM_H

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/X86/X86GuestExchange.h"

#include "llvm/ADT/StringRef.h"

#include <string>

namespace neverd {

inline constexpr char WindowsStartupAttribute[] = "neverd.windows_startup";
inline constexpr char X64InterruptedEntryAttribute[] =
    "neverd.x64_interrupted_entry";
inline constexpr char X64GuestEntryAsm[] = "# x86 guest entry";
inline constexpr char X64LinuxBootAsm[] = "jmp *$0";
inline constexpr char X64LinuxBootConstraints[] = "{rax},{rsi},~{memory}";

inline std::string x64GuestEntryName(uint64_t Register, uint16_t Bytes) {
  return llvm::StringRef(
             getTargetRegInfo(Arch::X64).GetRegName(Register, Bytes))
      .lower();
}

inline std::string x64GuestEntryConstraint(uint64_t Register, uint16_t Bytes) {
  return "={" + x64GuestEntryName(Register, Bytes) + "},~{memory}";
}

} // namespace neverd

#endif
