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
/// that takes it keeps its symbol for a native entry, which moves X8 to the
/// register its body takes the storage in, and a call to code that is no
/// such body passes it in X8 through the support routine
/// neverd_aarch64_call_with_result. Built for another target, which runs no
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
    "void neverd_aarch64_call_with_result(void);\n"
    "#endif\n\n";

/// The definition of the function \p Entry, declared by \p Signature with
/// the parameters \p Parameters, whose body \p Body takes the storage in
/// X<\p Register>: on AArch64 a native entry, elsewhere a call of the body.
inline std::string aarch64ResultEntryC(llvm::StringRef Signature,
                                       llvm::StringRef Entry, unsigned Register,
                                       llvm::StringRef Body,
                                       llvm::ArrayRef<std::string> Parameters,
                                       bool ReturnsValue) {
  std::string Text = "#if __neverd_aarch64_x8\n__attribute__((naked)) " +
                     Signature.str() + " {\n    __asm__ volatile(\"mov x" +
                     std::to_string(Register) +
                     ", x8\\n\\tb \" __neverd_x8_symbol(" + Body.str() +
                     "));\n}\n#else\n" + Signature.str() + " {\n    ";
  if (ReturnsValue)
    Text += "return ";
  Text += "((__typeof__(&" + Entry.str() + "))" + Body.str() + ")(";
  for (size_t I = 0; I < Parameters.size(); ++I)
    Text += (I ? ", " : "") + Parameters[I];
  return Text + ");\n}\n#endif\n";
}

/// The call of \p Callee, C that computes code, which hands it \p Storage
/// beside \p Arguments, of the C types \p Types, and yields \p Return.
inline std::string aarch64ResultCallC(llvm::StringRef Return,
                                      llvm::StringRef Callee,
                                      llvm::StringRef Storage,
                                      llvm::ArrayRef<std::string> Types,
                                      llvm::ArrayRef<std::string> Arguments) {
  std::string Native = "void *, void *", Portable, Values, Passed;
  for (size_t I = 0; I < Types.size() && I < Arguments.size(); ++I) {
    Native += ", " + Types[I];
    Portable += Types[I] + ", ";
    Values += ", " + Arguments[I];
    Passed += Arguments[I] + ", ";
  }
  const std::string Pointer = "(void *)(" + Storage.str() + ")";
  return "__builtin_choose_expr(__neverd_aarch64_x8, ((" + Return.str() +
         " (*)(" + Native + "))" + kAArch64CallWithResult + ")((void *)(" +
         Callee.str() + "), " + Pointer + Values + "), ((" + Return.str() +
         " (*)(" + Portable + "void *))(" + Callee.str() + "))(" + Passed +
         Pointer + "))";
}

} // namespace neverd

#endif // NEVERD_BACKEND_C_RENDER_AARCH64_AARCH64RESULTSTORAGEC_H
