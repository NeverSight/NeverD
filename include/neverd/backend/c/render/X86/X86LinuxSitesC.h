//===- X86LinuxSitesC.h - Linux linked site projection ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_RENDER_X86_X86LINUXSITESC_H
#define NEVERD_BACKEND_C_RENDER_X86_X86LINUXSITESC_H

#include "neverd/backend/X86/X86LinuxSites.h"
#include "neverd/backend/c/render/CTypeFormat.h"

#include <array>

namespace neverd::x86_linux {

// Keep all three results tied to the same instruction. A second asm
// reading ECX after an ordinary C call can observe compiler scratch.
inline std::string getUser64C(bool NoCheck, const std::string &Address,
                              const std::array<std::string, 3> &Results) {
  const auto Call = NoCheck ? GetUser64NoCheckAsm : GetUser64Asm;
  std::string Text = "{ uint32_t __status, __lo, __hi; __asm__ volatile(\"" +
                     Call.str() +
                     "\" : \"=a\"(__status), \"=d\"(__lo), \"=c\"(__hi) : "
                     "\"0\"((uintptr_t)(" +
                     Address + ")) : \"memory\", \"cc\");";
  constexpr const char *Words[] = {"__status", "__lo", "__hi"};
  for (unsigned I = 0; I < Results.size(); ++I)
    if (!Results[I].empty())
      Text += " " + Results[I] + " = " + Words[I] + ";";
  return Text + " }\n";
}

inline std::string vaListC(const std::string &Address,
                           const std::string &LastNamed) {
  const std::string List = "*(__builtin_va_list *)(uintptr_t)(" + Address + ")";
  return LastNamed.empty()
             ? "__builtin_va_end(" + List + ")"
             : "__builtin_va_start(" + List + ", " + LastNamed + ")";
}

inline std::string warnCompareC(const WarnCompare &Form,
                                const std::string &Left,
                                const std::string &Right) {
  const auto Cast = "(uint" + std::to_string(8 * Form.Bytes) + "_t)(";
  const std::string Reg = Form.Bytes == 1 ? "q" : "r";
  return std::string("({ uint8_t __cond; __asm__(\"") + Form.Mnemonic +
         " %2, %1\" : \"=@cc" + Form.Condition + "\"(__cond) : \"" + Reg +
         "\"(" + Cast + Left + ")), \"i" + Reg + "\"(" + Cast + Right +
         "))); __cond; })";
}

inline std::string stackPointerC() {
  return "({ uintptr_t __sp; __asm__ volatile(\"movl %%esp, %0\" : "
         "\"=r\"(__sp) : : \"memory\"); __sp; })";
}

inline std::string irqStackC(llvm::ArrayRef<std::string> Args) {
  // All inputs must survive the entry helper. A memory operand could be
  // relative to the wrong RSP. Use only registers outside the clobber set.
  return "__asm__ volatile(\"movq %0, %%r11\\n\\tmovq %%rsp, (%%r11)\\n\\t"
         "movq %%r11, %%rsp\\n\\tcallq irq_enter_rcu\\n\\t"
         "movq %2, %%rsi\\n\\tmovq %1, %%rdi\\n\\tcallq "
         "__common_interrupt\\n\\t"
         "callq irq_exit_rcu\\n\\tpopq %%rsp\" : : "
         "\"r\"((uintptr_t)(" +
         Args[0] + ")), \"r\"((uintptr_t)(" + Args[1] +
         ")), \"r\"((uintptr_t)(" + Args[2] +
         ")) : "
         "\"rax\", \"rcx\", \"rdx\", \"rsi\", \"rdi\", \"r8\", \"r9\", "
         "\"r10\", \"r11\", "
         "\"memory\", \"cc\")";
}

inline std::string stackCallC(llvm::ArrayRef<std::string> Args) {
  std::string Result =
      "({ uintptr_t __bx, __ax, __dx, __cx; __asm__ volatile("
      "\"xchgl %%ebx, %%esp\\n\\tcalll *%%edi\\n\\tmovl %%ebx, %%esp\" : "
      "\"=b\"(__bx), \"=a\"(__ax), \"=d\"(__dx), \"=c\"(__cx) : "
      "\"D\"((uintptr_t)(" +
      Args.front() + "))";
  for (size_t I = 1; I < Args.size(); ++I)
    Result +=
        ", \"" + std::to_string(I - 1) + "\"((uintptr_t)(" + Args[I] + "))";
  return Result + " : \"memory\", \"cc\"); })";
}

inline std::string stateC(Arch A, const StateOp &Op,
                          llvm::ArrayRef<std::string> Args) {
  std::string Result = "({ uintptr_t __status; __asm__ volatile(\"" +
                       escapeCString(stateAsm(A, Op, false)) + "\" : ";
  const bool Tied = !Op.Mask || Op.Trap;
  Result += Tied ? "\"=a\"" : "\"=D\"";
  Result += "(__status) : \"r\"((uintptr_t)(" + Args[0] + ")), ";
  Result += Tied ? "\"0\"((uintptr_t)(" : "\"a\"((uint32_t)(";
  Result += Args[1] + ")), ";
  if (Op.Mask)
    Result += "\"d\"((uint32_t)(" + Args[2] + ")), ";
  return Result + "\"i\"(" + Args.back() +
         ") : " + stateClobbers(A, Op, false) + "); __status; })";
}

// Volatile alone permits the C compiler to merge identical asm on
// exclusive paths. Give each WARN or selector its own immediate input.
// It is not referenced in the template: neither code nor data acquires
// an extra byte, relocation, register or guest address.
inline std::string warningC(Arch A, llvm::ArrayRef<std::string> Args) {
  const bool Verbose = Args.size() == 3;
  std::string Result = "__asm__ volatile(\"" +
                       escapeCString(warningAsm(A, Verbose, false)) + "\" : : ";
  if (Verbose)
    Result += "\"i\"((uintptr_t)(" + Args[0] + ")), \"i\"(" + Args[1] + "), ";
  return Result + "\"i\"(" + Args.back() +
         "), \"i\"(__COUNTER__) : \"memory\")";
}

inline std::string labelC(Arch A, unsigned Size, bool Taken,
                          const std::string &Key) {
  return "({ uint32_t __branch_taken; __asm__ volatile(\"" +
         escapeCString(labelAsm(A, Size, Taken, false)) +
         "\" : \"=r\"(__branch_taken) : \"i\"((uintptr_t)(" + Key +
         ")), \"i\"(__COUNTER__)); __branch_taken; })";
}

} // namespace neverd::x86_linux

#endif // NEVERD_BACKEND_C_RENDER_X86_X86LINUXSITESC_H
