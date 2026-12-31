//===- X86LinuxRegisterHelper.h - Linux assembly calls --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_X86LINUXREGISTERHELPER_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_X86LINUXREGISTERHELPER_H

#include "I386Regparm.h"

#include "neverd/ir/med/X86/X86LinuxCall.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <stdexcept>

namespace neverd {

/// An external assembly symbol keeps its native ABI. An always-inlined
/// declaration lets C still use the recovered arguments and result. Never
/// define a second function with the helper's link name.
inline void writeX86LinuxRegisterHelper(llvm::raw_ostream &OS,
                                        llvm::StringRef Name, Arch TheArch,
                                        llvm::StringRef PairType = {}) {
  const bool Wide = TheArch == Arch::X64;
  if (!Wide && Name.starts_with("atomic64_")) {
    writeI386Atomic64Write(OS, Name);
    return;
  }
  const bool Store = Name.starts_with("__put_user_");
  const auto Bytes = x86LinuxUserAccessBytes(Name, Store);
  if (!Bytes || (!Store && !Wide))
    throw std::invalid_argument("Invalid x86 Linux user access");

  // Inline asm does not make this a non-leaf in the compiler's view.
  // Protect even a caller built with the SysV red zone enabled.
  const auto Call = [&] {
    OS << "    __asm__ volatile(\"";
    if (Wide)
      OS << "leaq -128(%%rsp), %%rsp\\n\\t";
    OS << "call " << Name;
    if (Wide)
      OS << "\\n\\tleaq 128(%%rsp), %%rsp";
    OS << "\" : ";
  };
  OS << "extern __inline__ __attribute__((__gnu_inline__, __always_inline__)) ";
  if (!Store) {
    // HighC packs RDX:RAX as an integer, LLVM C keeps its two-word record.
    OS << (PairType.empty() ? llvm::StringRef("unsigned __int128") : PairType)
       << " " << Name << "(uint64_t address) {\n"
       << "    uint64_t status, value;\n";
    Call();
    OS << "\"=a\"(status), \"=d\"(value) : \"0\"(address) : \"cc\", "
          "\"memory\");\n";
    if (PairType.empty())
      OS << "    return ((unsigned __int128)value << 64) | status;\n";
    else
      OS << "    return (" << PairType << "){status, value};\n";
    OS << "}\n";
    return;
  }

  const bool Split = !Wide && Bytes == 8;
  OS << "int32_t " << Name << "(uint" << (Split ? 32 : 8 * Bytes)
     << "_t value, ";
  if (Split)
    OS << "uint32_t high, ";
  OS << (Wide ? "uint64_t" : "uint32_t") << " address) {\n";
  Call();
  OS << "\"+c\"(address) : \"a\"(value)";
  if (Split)
    OS << ", \"d\"(high)";
  OS << " : ";
  if (!Name.starts_with("__put_user_nocheck_"))
    OS << (Wide ? "\"rbx\", " : "\"ebx\", ");
  OS << "\"cc\", \"memory\");\n    return (int32_t)address;\n}\n";
}

} // namespace neverd

#endif
