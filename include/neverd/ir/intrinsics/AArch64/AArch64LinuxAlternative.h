//===- AArch64LinuxAlternative.h - Linux patch selection -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Builds the arm64 Linux alternatives assembly shared by the LLVM and C
/// emitters.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXALTERNATIVE_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXALTERNATIVE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"

namespace neverd {

inline constexpr char kMalformedAArch64LinuxAlternative[] =
    "arm64 Linux patch selector requires a 32-bit result and a constant "
    "CPU capability or a relocatable static key and an initial branch state";

// Emit the selector itself as an arm64 Linux alternative. This preserves the
// unpatched value, capability number and patched value when recompiling, even
// in early boot before a capability helper may be called.
inline std::string aarch64LinuxAlternativeAssembly(llvm::StringRef Result,
                                                   llvm::StringRef Cap) {
  return (llvm::Twine("661: mov ") + Result + ", #0\n.subsection 1\n663: mov " +
          Result +
          ", #1\n.previous\n.pushsection .altinstructions,\"a\"\n"
          ".balign 4\n.long 661b - .\n.long 663b - .\n.hword " +
          Cap + "\n.byte 4, 4\n.popsection")
      .str();
}

inline llvm::StringRef aarch64LinuxAlternativeLLVMAsm() {
  static const std::string Assembly =
      aarch64LinuxAlternativeAssembly("${0:w}", "${1:c}");
  return Assembly;
}

// MRS with a second, capability operand reads the per-CPU offset. A
// register transfer, not a test followed by two reads, is patched in place.
inline std::string aarch64LinuxPerCPUAssembly(llvm::StringRef Result,
                                              llvm::StringRef Cap) {
  return (llvm::Twine("661: mrs ") + Result +
          ", tpidr_el1\n.subsection 1\n663: mrs " + Result +
          ", tpidr_el2\n.previous\n.pushsection .altinstructions,\"a\"\n"
          ".balign 4\n.long 661b - .\n.long 663b - .\n.hword " +
          Cap + "\n.byte 4, 4\n.popsection")
      .str();
}

inline llvm::StringRef aarch64LinuxPerCPULLVMAsm() {
  static const std::string Assembly =
      aarch64LinuxPerCPUAssembly("$0", "${1:c}");
  return Assembly;
}

inline constexpr llvm::StringLiteral AArch64LinuxPerCPUConstraints =
    "=r,i,~{memory}";

// Keep the patch on the load itself: a selector and two loads would add a
// CFG split for each READ_ONCE and could let a compiler move one read.
struct AArch64LinuxLoadForm {
  unsigned Bytes;
  bool RCpc;
  std::string LLVMAssembly;

  AArch64LinuxLoadForm(unsigned Width, bool Relaxed)
      : Bytes(Width), RCpc(Relaxed),
        LLVMAssembly(assembly(Width == 8 ? "$0" : "${0:w}", "$1", "${2:c}")) {}

  std::string assembly(llvm::StringRef Result, llvm::StringRef Base,
                       llvm::StringRef Cap) const {
    const char *Suffix = Bytes == 1 ? "b" : Bytes == 2 ? "h" : "";
    const auto Args =
        (llvm::Twine(Suffix) + " " + Result + ", [" + Base + "]\n").str();
    return (llvm::Twine("661: ") + (RCpc ? "ldar" : "ldr") + Args +
            ".subsection 1\n" +
            (RCpc ? ".arch_extension rcpc\n663: ldapr" : "663: ldar") + Args +
            ".previous\n.pushsection .altinstructions,\"a\"\n"
            ".balign 4\n.long 661b - .\n.long 663b - .\n.hword " +
            Cap + "\n.byte 4, 4\n.popsection")
        .str();
  }
};

inline llvm::ArrayRef<AArch64LinuxLoadForm> aarch64LinuxLoadForms() {
  static const AArch64LinuxLoadForm Forms[] = {
      {1, false}, {2, false}, {4, false}, {8, false},
      {1, true},  {2, true},  {4, true},  {8, true}};
  return Forms;
}

inline const AArch64LinuxLoadForm *aarch64LinuxLoadForm(uint64_t Width,
                                                        uint64_t RCpc) {
  for (const auto &Form : aarch64LinuxLoadForms())
    if (Form.Bytes == Width && Form.RCpc == RCpc)
      return &Form;
  return nullptr;
}

inline constexpr llvm::StringLiteral AArch64LinuxLoadConstraints =
    "=r,r,i,~{memory}";
inline constexpr char kMalformedAArch64LinuxLoad[] =
    "malformed arm64 Linux alternative load";

// kvm_patch_physvirt_offset calls generate_mov_q for the first four
// instructions. It reads the MOVZ destination, not the fifth instruction.
// Keep its five-word footprint with an identity ADD: the real ADD/SUB is
// still at its original PC in the lifted stream.
inline std::string aarch64LinuxPhysvirtAssembly(llvm::StringRef Result,
                                                llvm::StringRef Cap) {
  return (llvm::Twine("661: movz ") + Result + ", #0\nnop\nnop\nnop\nadd " +
          Result + ", " + Result +
          ", xzr\n.pushsection .altinstructions,\"a\"\n.balign 4\n"
          ".long 661b - .\n.long kvm_patch_physvirt_offset - .\n.hword " +
          Cap + "\n.byte 20, 0\n.popsection")
      .str();
}

inline llvm::StringRef aarch64LinuxPhysvirtLLVMAsm() {
  static const std::string Assembly =
      aarch64LinuxPhysvirtAssembly("$0", "${1:c}");
  return Assembly;
}

// Preserve a static key's tagged relocation and the original NOP/B choice.
// The installable branch selects a temporary just as an alternative does.
// Preserve the original ALTERNATIVE_CB slot layout. The callback can
// replace it by five NOPs, a mask alone, or mask + rotated tag insertion.
inline std::string aarch64LinuxHypVAAssembly(llvm::StringRef Reg,
                                             llvm::StringRef Cap) {
  return (llvm::Twine("661: and ") + Reg + ", " + Reg + ", #1\nror " + Reg +
          ", " + Reg + ", #1\nadd " + Reg + ", " + Reg + ", #0\nadd " + Reg +
          ", " + Reg + ", #0, lsl #12\nror " + Reg + ", " + Reg +
          ", #63\n.pushsection .altinstructions,\"a\"\n.balign 4\n"
          ".long 661b - .\n.long kvm_update_va_mask - .\n.hword " +
          Cap + "\n.byte 20, 0\n.popsection")
      .str();
}

inline constexpr llvm::StringLiteral AArch64LinuxHypVAConstraints = "=r,0,i";
inline llvm::StringRef aarch64LinuxHypVALLVMAsm() {
  static const std::string Assembly = aarch64LinuxHypVAAssembly("$0", "${2:c}");
  return Assembly;
}

inline std::string aarch64LinuxJumpLabelAssembly(llvm::StringRef Result,
                                                 llvm::StringRef Key,
                                                 bool InitiallyTaken) {
  return (llvm::Twine("661: ") + (InitiallyTaken ? "b 662f" : "nop") +
          "\nmov " + Result + ", #0\nb 663f\n662: mov " + Result +
          ", #1\n663:\n.pushsection __jump_table,\"aw\"\n.balign 8\n"
          ".long 661b - .\n.long 662b - .\n.quad " +
          Key + " - .\n.popsection")
      .str();
}

inline llvm::StringRef aarch64LinuxJumpLabelLLVMAsm(bool InitiallyTaken) {
  static const std::string Branch =
      aarch64LinuxJumpLabelAssembly("${0:w}", "${1:c}", true);
  static const std::string Nop =
      aarch64LinuxJumpLabelAssembly("${0:w}", "${1:c}", false);
  return InitiallyTaken ? Branch : Nop;
}
inline constexpr llvm::StringLiteral AArch64LinuxAlternativeConstraints =
    "=r,i";

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64LINUXALTERNATIVE_H
