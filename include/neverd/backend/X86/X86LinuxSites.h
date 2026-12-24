//===- X86LinuxSites.h - Linux linked site assembly ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_X86_X86LINUXSITES_H
#define NEVERD_BACKEND_X86_X86LINUXSITES_H

#include "neverd/backend/llvm/X86/LLVMX86X87StateAsm.h"
#include "neverd/ir/X86/LinuxXstate.h"
#include "neverd/support/X86LinuxJumpLabel.h"

#include "llvm/ADT/StringRef.h"

#include <stdexcept>
#include <string>

namespace neverd::x86_linux {

inline constexpr llvm::StringLiteral GetUser64Asm = "calll __get_user_8";
inline constexpr llvm::StringLiteral GetUser64NoCheckAsm =
    "calll __get_user_nocheck_8";
inline constexpr llvm::StringLiteral GetUser64Constraints =
    "={ax},={dx},={cx},0,~{memory},~{dirflag},~{fpsr},~{flags}";

inline constexpr llvm::StringLiteral StackReadAsm = "movl %esp, $0";
inline constexpr llvm::StringLiteral StackReadConstraints = "=r,~{memory}";
inline constexpr llvm::StringLiteral StackCallAsm =
    "xchgl %ebx, %esp\n\tcalll *%edi\n\tmovl %ebx, %esp";
inline constexpr llvm::StringLiteral CallbackConstraints =
    "={bx},={ax},={dx},={cx},{di},0,1,2,~{memory},~{dirflag},~{fpsr},~{flags}";
inline constexpr llvm::StringLiteral InterruptConstraints =
    "={bx},={ax},={dx},={cx},{di},0,1,2,3,~{memory},~{dirflag},~{fpsr},~{"
    "flags}";

// The two ordinary C calls to the entry/exit helpers bracket the handler
// on both paths. Keep the same linked targets on the alternate stack.
inline constexpr llvm::StringLiteral IRQStackAsm =
    "movq $0, %r11\n\tmovq %rsp, (%r11)\n\tmovq %r11, %rsp\n\t"
    "callq irq_enter_rcu\n\tmovq $2, %rsi\n\tmovq $1, %rdi\n\t"
    "callq __common_interrupt\n\tcallq irq_exit_rcu\n\tpopq %rsp";
inline constexpr llvm::StringLiteral IRQStackConstraints =
    "r,r,r,~{ax},~{cx},~{dx},~{si},~{di},~{r8},~{r9},~{r10},~{r11},"
    "~{memory},~{dirflag},~{fpsr},~{flags}";

inline constexpr llvm::StringLiteral JumpConstraints = "=r,i";
inline constexpr llvm::StringLiteral WarnConstraints = "i,i,i,~{memory}";
inline constexpr llvm::StringLiteral CompactConstraints = "i,~{memory}";

// Keep the physical CMP for a range-constrained warning. Unlike a memory
// barrier this consumes just the two SSA values, and cannot introduce a
// reload. SETcc makes the LLVM result exactly 0 or 1; C can use the flags
// directly. Both projections validate against this same list of forms.
struct WarnCompare {
  NdOp Predicate;
  unsigned Bytes;
  const char *Mnemonic;
  const char *Condition;
  llvm::StringLiteral Assembly;

  llvm::StringRef constraints() const {
    return Bytes == 1 ? "=q,q,q,~{flags}" : "=q,r,r,~{flags}";
  }
};

inline constexpr WarnCompare WarnCompares[] = {
    {NdOp::INT_EQUAL, 1, "cmpb", "e", "cmpb $2, $1\n\tsete $0"},
    {NdOp::INT_EQUAL, 2, "cmpw", "e", "cmpw $2, $1\n\tsete $0"},
    {NdOp::INT_LESS, 4, "cmpl", "b", "cmpl $2, $1\n\tsetb $0"},
    {NdOp::INT_SLESS, 4, "cmpl", "l", "cmpl $2, $1\n\tsetl $0"},
};

inline const WarnCompare &warnCompare(uint64_t Predicate, unsigned Bytes) {
  for (const auto &Form : WarnCompares)
    if (unsigned(Form.Predicate) == Predicate && Form.Bytes == Bytes)
      return Form;
  throw std::invalid_argument("unsupported x86 Linux warning comparison");
}

inline bool validLabel(uint64_t Size, uint64_t Taken) {
  return (Size == 2 || Size == 5) && Taken <= 1;
}

inline bool validWarning(uint64_t Line, uint64_t Flags) {
  return Line <= UINT16_MAX && Flags <= UINT16_MAX && (Flags & 1);
}

// EX_TYPE_FAULT_MCE_SAFE always delivers the exception number in AX.
// For an immediate error, name the output register allocated by the new
// asm, not the original guest register. DI leaves both mask inputs free.
inline uint32_t faultDescriptor(const StateOp &Op, uint16_t Immediate) {
  if (Op.Trap)
    return 15;
  return (uint32_t(Immediate) << 16) | (Op.Mask ? 7u << 8 : 0u) | 17u;
}

inline std::string stateClobbers(Arch A, const StateOp &Op, bool LLVM) {
  if (!Op.Replaces)
    return LLVM ? "~{memory}" : "\"memory\"";
  std::string Clobbers = (LLVM ? x87StateConstraints(X87StateEffect::Reset)
                               : x87StateCClobbers(X87StateEffect::Reset))
                             .str();
  // FRSTOR and FNSAVE affect the legacy bank only. The extended forms
  // may replace every architectural SSE register.
  if (Op.IA32 != Intrinsic::X87Frstor && Op.IA32 != Intrinsic::X87Fnsave)
    for (unsigned N = 0; N < (A == Arch::X64 ? 16u : 8u); ++N) {
      Clobbers += LLVM ? ",~{xmm" : ", \"xmm";
      Clobbers += std::to_string(N);
      Clobbers += LLVM ? "}" : "\"";
    }
  return Clobbers;
}

inline std::string stateConstraints(Arch A, const StateOp &Op) {
  const char *Inputs = !Op.Mask  ? "={ax},r,0,i,"
                       : Op.Trap ? "={ax},r,0,{dx},i,"
                                 : "={di},r,{ax},{dx},i,";
  return Inputs + stateClobbers(A, Op, true);
}

inline std::string stateAsm(Arch A, const StateOp &Op, bool LLVM) {
  std::string Asm = "661: ";
  Asm += Op.Mnemonic;
  if (A == Arch::X64)
    Asm += "64";
  Asm += LLVM ? " ($1)" : " (%1)";
  if (Op.Mask)
    Asm += LLVM ? "\nmovl $$0, ${0:k}" : "\nmovl $0, %k0";
  Asm += "\n662:\n.pushsection __ex_table,\"a\"\n.balign 4\n"
         ".long 661b - .\n.long 662b - .\n.long ";
  if (Op.Mask)
    Asm += LLVM ? "${4:c}" : "%c4";
  else
    Asm += LLVM ? "${3:c}" : "%c3";
  return Asm + "\n.popsection";
}

// A raw UD2 is essential here: neither a nonreturning trap nor a debugger
// breakpoint denotes a WARN. Retain the file relocation and every flag bit.
inline std::string warningAsm(Arch A, bool Verbose, bool LLVM) {
  std::string Asm = "661: ud2\n.pushsection __bug_table,\"aw\"\n.balign 4\n"
                    ".long 661b";
  if (A == Arch::X64)
    Asm += " - .";
  if (Verbose) {
    Asm += LLVM ? "\n.long ${0:c}" : "\n.long %c0";
    if (A == Arch::X64)
      Asm += " - .";
    Asm += LLVM ? "\n.short ${1:c}, ${2:c}" : "\n.short %c1, %c2";
  } else {
    Asm += LLVM ? "\n.short ${0:c}, 0" : "\n.short %c0, 0";
  }
  return Asm + "\n.popsection";
}

// The installed instruction must not relax to a different width. Neither
// path may change flags. The tagged key is a relocation, never a load.
inline std::string labelAsm(Arch A, unsigned Size, bool Taken, bool LLVM) {
  if (!validLabel(Size, Taken))
    throw std::invalid_argument("invalid x86 Linux jump label width");
  std::string Asm = "661: .byte ";
  if (Taken)
    Asm += Size == 2 ? "0xeb\n.byte 662f - . - 1" : "0xe9\n.long 662f - . - 4";
  else {
    for (uint8_t Byte : x86LinuxLabelNop(A, Size)) {
      Asm += std::to_string(Byte);
      Asm += ',';
    }
    Asm.pop_back();
  }
  Asm += LLVM ? "\nmovl $$0, ${0:k}\njmp 663f\n662: movl $$1, ${0:k}"
              : "\nmovl $0, %k0\njmp 663f\n662: movl $1, %k0";
  Asm += "\n663:\n.pushsection __jump_table,\"aw\"\n.balign ";
  Asm += A == Arch::X64 ? "8" : "4";
  Asm += "\n.long 661b - .\n.long 662b - .\n";
  Asm += A == Arch::X64 ? ".quad " : ".long ";
  Asm += LLVM ? "${1:c}" : "%c1";
  return Asm + " - .\n.popsection";
}

} // namespace neverd::x86_linux

#endif // NEVERD_BACKEND_X86_X86LINUXSITES_H
