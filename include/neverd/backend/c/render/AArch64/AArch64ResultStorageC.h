//===- AArch64ResultStorageC.h - Result storage in X8 as C ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// C for AArch64 result storage in X8, the indirect result location register
/// (LLVMIndirectResult.h). Translated C takes the storage as its last
/// parameter; native code hands it over in X8. Built for AArch64, a function
/// that takes it keeps its symbol for a native entry, which moves X8 to its
/// body's next register or stack slot. A call to native code passes X8 via
/// the support routines. Built for another target, which runs no
/// native AArch64 code, the symbol and the call keep the C's own convention,
/// and the text stays portable C.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64RESULTSTORAGEC_H
#define NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64RESULTSTORAGEC_H

#include "neverd/backend/llvm/AArch64/LLVMIndirectResult.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <string>

namespace neverd {

/// The macros the entries and calls below read, written once before a
/// unit's code: whether the C is built for AArch64, and a function's symbol
/// as the target's assembler spells it.
inline constexpr char kAArch64ResultStorageCHeader[] =
    "#ifndef __neverd_aarch64_x8\n"
    "#if defined(__aarch64__)\n"
    "#define __neverd_aarch64_x8 1\n"
    "#else\n"
    "#define __neverd_aarch64_x8 0\n"
    "#endif\n"
    "#define __neverd_x8_text(x) #x\n"
    "#define __neverd_x8_label(x) __neverd_x8_text(x)\n"
    "#define __neverd_x8_symbol(name) "
    "__neverd_x8_label(__USER_LABEL_PREFIX__) #name\n"
    "void neverd_aarch64_call_with_result_regs(void);\n"
    "void neverd_aarch64_call_with_result_one_slot(void);\n"
    "void neverd_aarch64_call_with_result(void);\n"
    "void neverd_aarch64_call_with_stacked_result(void);\n"
    "#endif\n\n";

/// The definition of the function \p Entry, declared by \p Signature with
/// the parameters \p Parameters. The storage follows \p Register scalar
/// words: in a register if available, else on the stack. On non-AArch64
/// targets, use a plain call of \p Body.
inline std::string aarch64ResultEntryC(llvm::StringRef Signature,
                                       llvm::StringRef Entry, unsigned Register,
                                       llvm::StringRef Body,
                                       llvm::ArrayRef<std::string> Parameters,
                                       bool ReturnsValue) {
  std::string Text = "#if __neverd_aarch64_x8\n__attribute__((naked)) " +
                     Signature.str() + " {\n    __asm__ volatile(\"";
  if (Register < kAArch64CallWithResultIntegerArguments) {
    Text += "mov x" + std::to_string(Register) + ", x8\\n\\tb ";
  } else {
    // ADR reaches a local BTI c landing even for a body out of ADR range.
    // The support routine calls it on a fresh frame with X8 appended.
    const unsigned Slots = Register - kAArch64CallWithResultIntegerArguments;
    Text += "adr x9, 1f\\n\\tmov w10, #" + std::to_string(Slots & 0xffff);
    if (Slots >> 16)
      Text += "\\n\\tmovk w10, #" + std::to_string(Slots >> 16) + ", lsl #16";
    Text += "\\n\\tb \" __neverd_x8_symbol("
            "neverd_aarch64_enter_with_stacked_result) "
            "\"\\n1:\\thint #34\\n\\tb ";
  }
  Text += "\" __neverd_x8_symbol(" + Body.str() + "));\n}\n#else\n" +
          Signature.str() + " {\n    ";
  if (ReturnsValue)
    Text += "return ";
  Text += "((__typeof__(&" + Entry.str() + "))" + Body.str() + ")(";
  for (size_t I = 0; I < Parameters.size(); ++I)
    Text += (I ? ", " : "") + Parameters[I];
  return Text + ");\n}\n#endif\n";
}

/// The call of \p Callee, C that computes code, which hands it \p Storage
/// beside \p Arguments, of the C types \p Types, and yields \p Return.
inline std::string
aarch64ResultCallC(llvm::StringRef Return, llvm::StringRef Callee,
                   llvm::StringRef Storage, llvm::ArrayRef<std::string> Types,
                   llvm::ArrayRef<std::string> Arguments, unsigned Integers) {
  const unsigned StackWords =
      Integers > kAArch64CallWithResultIntegerArguments
          ? Integers - kAArch64CallWithResultIntegerArguments
          : 0;
  std::string Native = "void *, void *", Portable, Values, Passed;
  // For a stack call, leave X3..X7 and the stack arguments in place.
  // The displaced X0..X2 follow the last ordinary word on the stack.
  if (StackWords) {
    Native += ", uint64_t";
    Values += ", " + std::to_string(StackWords);
  }
  for (size_t I = 0; I < Types.size() && I < Arguments.size(); ++I) {
    const size_t J = StackWords ? (I + 3) % Types.size() : I;
    Native += ", " + Types[J];
    Portable += Types[I] + ", ";
    Values += ", " + Arguments[J];
    Passed += Arguments[I] + ", ";
  }
  const std::string Pointer = "(void *)(" + Storage.str() + ")";
  // The callee and result consume X0 and X1. Only load arguments that
  // actually spilled: a tail call can reach the very top of the stack.
  const char *Bridge = kAArch64CallWithResult;
  if (StackWords)
    Bridge = "neverd_aarch64_call_with_stacked_result";
  else if (Integers <= kAArch64CallWithResultIntegerArguments - 2)
    Bridge = "neverd_aarch64_call_with_result_regs";
  else if (Integers == kAArch64CallWithResultIntegerArguments - 1)
    Bridge = "neverd_aarch64_call_with_result_one_slot";
  return "__builtin_choose_expr(__neverd_aarch64_x8, ((" + Return.str() +
         " (*)(" + Native + "))" + Bridge + ")((void *)(" + Callee.str() +
         "), " + Pointer + Values + "), ((" + Return.str() + " (*)(" +
         Portable + "void *))(" + Callee.str() + "))(" + Passed + Pointer +
         "))";
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64RESULTSTORAGEC_H
