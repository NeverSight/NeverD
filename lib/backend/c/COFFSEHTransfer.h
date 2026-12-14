//===- COFFSEHTransfer.h - Leaving a Windows finally clause -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Clang outlines a __finally as a separate function. A branch to a label in
/// its parent produces invalid LLVM IR. Return to the parent immediately before
/// this try and let the parent's goto leave exactly the enclosing scopes it
/// crosses. The capture must stay inside every enclosing try.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_COFFSEHTRANSFER_H
#define NEVERD_LIB_BACKEND_C_COFFSEHTRANSFER_H

#include "neverd/Common.h"
#include "neverd/backend/c/render/CTypeFormat.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <string>

namespace neverd::c_stub {

inline constexpr llvm::StringLiteral ClangWinEH =
    "#if defined(__clang__) && defined(_MSC_VER)\n";

/// State belongs to the active invocation of this try. A recursive entry or
/// another cleanup nested inside it needs its own saved context. Keep restore
/// opaque to Clang: marking it noreturn can remove the enclosing filter that
/// the Windows dispatcher must find before it invokes this cleanup.
inline void beginSEHTransfer(llvm::raw_ostream &OS, Arch Target,
                             llvm::StringRef Label, int Indent) {
  writeCIndentedSnippet(OS, ClangWinEH, Indent);
  writeCIndentedSnippet(OS, "{\n", Indent);
  if (Target == Arch::X86) {
    // The Win32 CRT saves sixteen words including the registration chain.
    // A count of zero captures the current level without an unwind callback.
    writeCIndentedSnippet(
        OS,
        "extern __attribute__((returns_twice)) int __cdecl "
        "__neverd_seh_save(int *, int, ...) __asm__(\"__setjmp3\");\n"
        "extern void __cdecl __neverd_seh_restore(void *, int) "
        "__asm__(\"_longjmp\");\n"
        "int __neverd_seh_state[16];\n"
        "if (__neverd_seh_save(__neverd_seh_state, 0)) ",
        Indent + 1);
  } else {
    // The table-driven ABIs have no registration chain. Restore the saved
    // context directly. A second unwind here could run the outer finally twice.
    // Windows CONTEXT includes floating point and debug state.
    const unsigned Size = Target == Arch::ARM       ? 416
                          : Target == Arch::AArch64 ? 912
                                                    : 1232;
    writeCIndentedSnippet(
        OS,
        "extern __attribute__((returns_twice)) void "
        "__neverd_seh_save(void *) __asm__(\"RtlCaptureContext\");\n"
        "extern void __neverd_seh_restore(void *, void *) "
        "__asm__(\"RtlRestoreContext\");\n"
        "__declspec(align(16)) unsigned char __neverd_seh_state[" +
            std::to_string(Size) +
            "];\n"
            "volatile unsigned char __neverd_seh_resume = 0;\n"
            "__neverd_seh_save(__neverd_seh_state);\n",
        Indent + 1);
    // Thumb's CBZ has a short forward range. Testing the exact resume
    // value keeps Clang from selecting an out-of-range CBZ across a large
    // group of outlined cleanups.
    writeCIndentedSnippet(OS,
                          Target == Arch::ARM ? "if (__neverd_seh_resume == 1) "
                                              : "if (__neverd_seh_resume) ",
                          Indent + 1);
  }
  OS << "goto " << Label << ";\n";
  writeCIndentedSnippet(OS, "#endif\n", Indent);
}

inline void resumeSEHParent(llvm::raw_ostream &OS, Arch Target,
                            llvm::StringRef Label, int Indent,
                            llvm::StringRef Note = {}) {
  OS << ClangWinEH;
  writeCIndentedSnippet(
      OS,
      Target == Arch::X86
          ? "__neverd_seh_restore(__neverd_seh_state, 1);\n"
          : "__neverd_seh_resume = 1;\n"
            "__neverd_seh_restore(__neverd_seh_state, (void *)0);\n",
      Indent);
  writeCIndentedSnippet(OS, "#else\ngoto ", Indent);
  OS << Label << ";";
  if (!Note.empty())
    OS << " " << Note;
  OS << "\n";
  writeCIndentedSnippet(OS, "#endif\n", Indent);
}

inline void endSEHTransfer(llvm::raw_ostream &OS, int Indent) {
  writeCIndentedSnippet(OS, ClangWinEH, Indent);
  writeCIndentedSnippet(OS, "}\n#endif\n", Indent);
}

} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_COFFSEHTRANSFER_H
