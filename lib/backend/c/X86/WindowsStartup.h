//===- WindowsStartup.h - Windows CRT startup adapter --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve the original zero-argument entry by transferring the saved
/// register to a private C body before the compiler can reuse it.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_X86_WINDOWSSTARTUP_H
#define NEVERD_LIB_BACKEND_C_X86_WINDOWSSTARTUP_H

#include "neverd/Common.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <stdexcept>
#include <string>

namespace neverd::c_stub {
inline bool isWindowsStartupInput(Arch A, uint64_t Reg, unsigned Size) {
  return (A == Arch::X86 && Reg == x86reg::RSI && Size == 4) ||
         (A == Arch::X64 && Reg == x86reg::RBX && (Size == 4 || Size == 8));
}

inline std::string startupValue(Arch A, uint64_t Reg, unsigned Size) {
  if (!isWindowsStartupInput(A, Reg, Size))
    throw std::invalid_argument("invalid startup register input");
  return Size == 4 ? "((uint32_t)neverd_startup_reg)" : "neverd_startup_reg";
}

inline void writeStartupEntry(llvm::raw_ostream &OS, Arch A,
                              llvm::StringRef Signature, llvm::StringRef Name,
                              llvm::StringRef Return) {
  const bool Wide = A == Arch::X64;
  const auto Body = "neverd_startup_" + Name.str();
  const auto Word = Wide ? "uint64_t" : "uint32_t";
  if ((!Wide && A != Arch::X86) ||
      (Return != Word && Return != (Wide ? "int64_t" : "int32_t")) ||
      (!Signature.ends_with((Name + "()").str()) &&
       !Signature.ends_with((Name + "(void)").str())))
    throw std::invalid_argument(
        "Windows startup requires an unmodified zero-argument entry");
  // The leaf changes no nonvolatile register and creates no frame. The tail
  // transfer keeps the original return address, Win64 home area and alignment.
  // On Win32 one fastcall register argument consumes no stack argument slots.
  OS << (Wide ? "#if !defined(__x86_64__)" : "#if !defined(__i386__)")
     << " || !defined(_WIN32)\n#error \"Windows CRT entry requires the "
        "original architecture\"\n#endif\n"
        "__attribute__((naked)) "
     << Signature << " {\n    __asm__(\""
     << (Wide ? "movq %rbx, %rcx" : "movl %esi, %ecx") << "\\n\\tjmp " << Body
     << "\");\n}\n";
  const auto Private = Return.str() + (Wide ? " " : " __fastcall ") + Body +
                       "(" + Word + " neverd_startup_reg)";
  OS << "static " << Private << " __asm__(\"" << Body << "\");\n"
     << "static __attribute__((used, noinline)) " << Private << " {\n";
}
} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_X86_WINDOWSSTARTUP_H
