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

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/backend/c/render/CTypeFormat.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <string>

namespace neverd::c_stub {

inline constexpr llvm::StringLiteral ClangWinEH =
    "#if defined(__clang__) && defined(_MSC_VER)\n";

/// In Win32 EH funclets Clang can reserve the base register both for
/// realignment and for inline assembly. Align the address inside byte
/// storage so FWAIT and the callee saves can stay in their original scope.
inline std::string win32AlignedRecord(llvm::StringRef Tag,
                                      llvm::StringRef Pointer) {
  constexpr uint64_t Mask = kSyntheticStackAlignment - 1;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  OS << ClangWinEH;
  OS << "    uint8_t __neverd_frame[sizeof(" << Tag << ") + " << Mask
     << "];\n    " << Tag << " *const " << Pointer << " = (" << Tag
     << " *)(((uintptr_t)__neverd_frame + " << Mask << ") & ~(uintptr_t)"
     << Mask << ");\n#else\n";
  OS << "    _Alignas(" << kSyntheticStackAlignment << ") " << Tag
     << " __neverd_frame;\n    " << Tag << " *const " << Pointer
     << " = &__neverd_frame;\n#endif\n";
  return Text;
}

/// Clang emits EH3 records on i386 even for C projected from EH4. Keep
/// _setjmp3 in its caller and read the level installed by that compiler.
/// Only the private copy passed to the CRT needs LLVM's virtual frame base.
/// The buffer restored by longjmp must retain the real EBP.
inline constexpr llvm::StringLiteral ClangRegistrationCapture = R"c(
#ifndef __NEVERD_REGISTRATION_CAPTURE
#define __NEVERD_REGISTRATION_CAPTURE
#if defined(__clang__) && defined(_MSC_VER) && defined(__i386__)
extern void __stdcall __neverd_eh3_unwind(void *) __asm__("__seh_longjmp_unwind@4");
static void __stdcall __neverd_parent_unwind(void *context) {
    uint32_t local[16];
    __builtin_memcpy(local, context, sizeof(local));
    if (local[6] && local[6] != UINT32_MAX)
        local[0] = local[6] + 16;
    __neverd_eh3_unwind(local);
}
static int __neverd_current_level(void) {
    uintptr_t registration = *(volatile unsigned __attribute__((address_space(257))) *)0;
    return ((volatile int *)registration)[3];
}
#define __neverd_eh3_setjmp(buf, count, unwind, level) \
    _setjmp3((buf), 2, (uint32_t)(void *)__neverd_parent_unwind, __neverd_current_level())
#define __neverd_eh4_setjmp(buf, count, unwind, level, cookie) \
    __neverd_eh3_setjmp(buf, count, unwind, level)
#else
#define __neverd_eh3_setjmp _setjmp3
#define __neverd_eh4_setjmp _setjmp3
#endif
#endif
)c";

// The i386 WinEH state pass can reset the registration level between
// adjacent cleanups before a potentially faulting load. An out-of-line
// volatile read gives the call its own unwind edge, with one memory access.
inline constexpr llvm::StringLiteral ClangRegistrationRead = R"c(
#ifndef __NEVERD_SEH_LOAD32
#define __NEVERD_SEH_LOAD32
#if defined(__clang__) && defined(_MSC_VER) && defined(__i386__)
__attribute__((noinline)) static uint32_t __neverd_seh_load32(volatile uint32_t *p) {
    return *p;
}
#else
#define __neverd_seh_load32(p) (*(p))
#endif
#endif
)c";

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
