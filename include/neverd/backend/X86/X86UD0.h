//===- X86UD0.h - Native UD0 emission --------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The encoded x64 UD0 shared by LLVM emission and both C writers.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_X86_X86UD0_H
#define NEVERD_BACKEND_X86_X86UD0_H

#include "neverd/ir/X86/X86UndefinedOpcodeRules.h"

#include <stdexcept>
#include <string>

namespace neverd {

inline constexpr char X86UD0NativeName[] = "llvm.x86.ud0";
inline constexpr char X86UD0AssemblyTag[] = "neverd.x86.ud0";
inline constexpr char X86UD0EntryAttribute[] = "neverd.x86.ud0.entry";
inline constexpr char X86UD0Constraints[] = "i,i,i,~{memory}";
inline constexpr X86UD0Encoding X86UD0OpcodeOnly{X86PagedCode64UD0OpcodeBytes,
                                                 0xff0f, 0};

inline X86UD0Encoding requireX86UD0Encoding(uint64_t Size, uint64_t Low,
                                            uint64_t High) {
  auto Encoding = X86UD0Encoding::fromWords(Size, Low, High);
  if (!Encoding)
    throw std::invalid_argument("invalid x64 UD0 instruction bytes");
  return *Encoding;
}

inline std::string x86UD0EntryNOPs(uint64_t Count) {
  return ".fill " + std::to_string(Count) + ", 1, 0x90";
}

inline std::string x86UD0Assembly(const X86UD0Encoding &Encoding) {
  std::string Text = ".byte ";
  for (unsigned I = 0; I < Encoding.Size; ++I) {
    if (I)
      Text += ", ";
    Text += std::to_string(Encoding.byte(I));
  }
  return Text;
}

} // namespace neverd

#endif // NEVERD_BACKEND_X86_X86UD0_H
