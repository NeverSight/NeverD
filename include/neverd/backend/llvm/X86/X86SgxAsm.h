//===- X86SgxAsm.h - Owned SGX assembly completion ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Save rAX before collecting CF/ZF in AL/AH. MOV and SETcc preserve flags,
/// need no stack scratch or LAHF feature, and leave rCX/rDX untouched.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_X86_X86SGXASM_H
#define NEVERD_BACKEND_LLVM_X86_X86SGXASM_H

#include "neverd/ir/intrinsics/X86/X86Sgx.h"

#include <array>
#include <optional>
#include <string>

namespace neverd {

struct X86SgxAsm {
  std::string Text;
  std::string Constraints;
  uint16_t WordBytes;
  bool LinuxFixup;
  std::array<const char *, 3> OutputConstraints = {"=&r", "={bx}", "={ax}"};
  std::array<const char *, 4> InputConstraints = {"{ax}", "1", "{cx}", "{dx}"};
};

inline std::optional<X86SgxAsm> x86SgxAsm(Intrinsic Id, Arch A) {
  if (!isX86SgxIntrinsic(Id) || (A != Arch::X86 && A != Arch::X64))
    return std::nullopt;
  const bool Fixup = Id == Intrinsic::X86LinuxEncls;
  const auto *Save = A == Arch::X64 ? "\n\tmovq %rax,$0" : "\n\tmovl %eax,$0";
  X86SgxAsm P{Fixup                       ? "661: encls"
              : Id == Intrinsic::X86Encls ? "encls"
                                          : "enclv",
              {},
              static_cast<uint16_t>(A == Arch::X64 ? 8 : 4),
              Fixup};
  P.Text += Save;
  P.Text += "\n\tsetc %al\n\tsetz %ah";
  if (Fixup) {
    // Save the kernel-supplied AX before marking the fault in the
    // auxiliary flag pair. Never infer success from the leaf's AX value.
    P.Text += "\n\tjmp 663f\n662:";
    P.Text += Save;
    P.Text += "\n\txorl %eax,%eax\n\tdecl %eax\n663:\n"
              ".pushsection __ex_table,\"a\"\n.balign 4\n"
              ".long 661b - .\n.long 662b - .\n.long 18\n.popsection";
  }
  for (const auto *C : P.OutputConstraints)
    P.Constraints += std::string(C) + ',';
  for (const auto *C : P.InputConstraints)
    P.Constraints += std::string(C) + ',';
  P.Constraints += "~{flags},~{memory}";
  return P;
}

} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_X86_X86SGXASM_H
