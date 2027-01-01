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
#include "neverd/backend/llvm/X86/X86RegistrationSEHJump.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/raw_ostream.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

namespace neverd::c_stub {

inline constexpr llvm::StringLiteral ClangWinEH =
    "#if defined(__clang__) && defined(_MSC_VER)\n";

/// Clang resumes a Win32 handler with the dispatcher's register values.
/// Force the prologue and epilogue to preserve all three caller values.
inline void preserveWin32HandlerRegisters(llvm::raw_ostream &OS) {
  OS << ClangWinEH
     << "    __asm__ volatile (\"\" ::: \"esi\", \"edi\", "
        "\"ebx\");\n#endif\n";
}

/// The storage that win32AlignedStorage declares.
inline constexpr llvm::StringLiteral Win32AlignedStorage = "__neverd_frame";

/// The frame of a function with a `__finally` on 32-bit x86. In Win32 EH
/// funclets Clang can reserve the base register both for realignment and for
/// inline assembly, and up to Clang 23 it may refuse a realigned function that
/// has any: its own, or that of a function it expands there. Align the address
/// inside byte storage so FWAIT and the callee saves can stay in their
/// original scope.
inline std::string win32AlignedStorage(const llvm::Twine &Bytes,
                                       const llvm::Twine &Object,
                                       const llvm::Twine &Pointer,
                                       const llvm::Twine &PointerType) {
  constexpr uint64_t Mask = kSyntheticStackAlignment - 1;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  OS << ClangWinEH << "    uint8_t " << Win32AlignedStorage << "[" << Bytes
     << " + " << Mask << "];\n    " << Pointer << " = (" << PointerType
     << ")(((uintptr_t)" << Win32AlignedStorage << " + " << Mask
     << ") & ~(uintptr_t)" << Mask << ");\n#else\n    _Alignas("
     << kSyntheticStackAlignment << ") " << Object << ";\n    " << Pointer
     << " = &" << Win32AlignedStorage << ";\n#endif\n";
  return Text;
}

/// Declare \p Pointer to such a frame, a record with the tag \p Tag.
inline std::string win32AlignedRecord(llvm::StringRef Tag,
                                      llvm::StringRef Pointer) {
  return win32AlignedStorage("sizeof(" + Tag + ")",
                             Tag + " " + Win32AlignedStorage,
                             Tag + " *const " + Pointer, Tag + " *");
}

/// Declare \p Pointer to one that is an array of \p Size bytes.
inline std::string win32AlignedBytes(uint64_t Size, llvm::StringRef Pointer) {
  const std::string Bytes = std::to_string(Size);
  return win32AlignedStorage(
      Bytes, "uint8_t " + Win32AlignedStorage + "[" + Bytes + "]",
      "uint8_t (*const " + Pointer + ")[" + Bytes + "]",
      "uint8_t (*)[" + Bytes + "]");
}

/// Both C backends require the unpatched Win32 import jump and its exact
/// CRT slot. A callback with a similar symbol can use a different protocol.
inline bool isRegistrationImportThunk(const BinaryImage &Image, va_t Address,
                                      llvm::StringRef Expected) {
  constexpr unsigned ThunkBytes = 6;
  if (Address < Image.Base || Address > UINT32_MAX - ThunkBytes ||
      !Image.isCodeRange(Address, ThunkBytes) ||
      Image.functionHasBytePatch(Address))
    return false;
  const auto *Bytes = Image.readVA(Address, ThunkBytes);
  if (!Bytes || Bytes[0] != 0xff || Bytes[1] != 0x25)
    return false;
  const auto Slot = llvm::support::endian::read32le(Bytes + 2);
  const auto *Import = Image.findImportAt(Slot);
  return Import && Import->IATAddr == Slot && Import->Name == Expected &&
         llvm::StringRef(Import->Module).equals_insensitive("vcruntime140.dll");
}

inline bool isRegistrationUnwindThunk(const BinaryImage &Image, va_t Address,
                                      bool EH4) {
  return isRegistrationImportThunk(Image, Address,
                                   EH4 ? x86_registration::SEH4JumpUnwindName
                                       : x86_registration::SEHJumpUnwindName);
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

/// \p Variable of a try, which its `__finally` uses.  Clang gives a `__finally`
/// nested in another the frame of the function, and looks there even for what
/// the outer one declares.  The function's own try statement therefore declares
/// what the nested ones use, and \p Number tells those apart; zero names the
/// variable that a try's own statement declares.
inline std::string finallyVariable(llvm::StringRef Variable, unsigned Number) {
  return Number ? (Variable + "_" + llvm::Twine(Number)).str() : Variable.str();
}

/// The ways one `__finally` clause leaves for its parent.
struct SEHTransfer {
  /// How many places its jumps go to, each known by a number from 1 on.
  size_t Exits = 1;
  /// See finallyVariable.
  unsigned Number = 0;

  /// The most ways the number that tells them apart holds.
  static constexpr size_t MaxExits = std::numeric_limits<uint8_t>::max();

  std::string state() const {
    return finallyVariable("__neverd_seh_state", Number);
  }
  std::string resume() const {
    return finallyVariable("__neverd_seh_resume", Number);
  }
};

/// The declaration of the place \p Transfer keeps the parent's context in.
inline std::string sehTransferState(Arch Target, const SEHTransfer &Transfer) {
  // The Win32 CRT saves sixteen words including the registration chain.
  if (Target == Arch::X86)
    return "int " + Transfer.state() + "[16];\n";
  // Windows SDK winnt.h: CONTEXT on x64, ARM64 and ARM32.
  const unsigned Size = Target == Arch::AArch64 ? 912
                        : Target == Arch::ARM   ? 416
                                                : 1232;
  return "__declspec(align(16)) unsigned char " + Transfer.state() + "[" +
         std::to_string(Size) + "];\n";
}

/// Whether \p Transfer keeps the number of the way it leaves by. The Win32
/// CRT's own result tells one way from the first run.
inline bool sehTransferCounts(Arch Target, const SEHTransfer &Transfer) {
  return Target != Arch::X86 || Transfer.Exits != 1;
}

/// The statements of a clause that put its parent back before the try, from
/// where it leaves by way \p Way.
inline std::string
sehTransferStatements(Arch Target, const SEHTransfer &Transfer, size_t Way) {
  assert(Way && Way <= Transfer.Exits && "no such way out");
  std::string Text;
  if (sehTransferCounts(Target, Transfer))
    Text = Transfer.resume() + " = " + std::to_string(Way) + ";\n";
  return Text + "__neverd_seh_restore(" + Transfer.state() +
         (Target == Arch::X86 ? ", 1);\n" : ", (void *)0);\n");
}

/// State belongs to the active invocation of this try. A recursive entry or
/// another cleanup nested inside it needs its own saved context. Keep restore
/// opaque to Clang: marking it noreturn can remove the enclosing filter that
/// the Windows dispatcher must find before it invokes this cleanup. \p Exits
/// holds the statement that leaves by each way.
inline void beginSEHTransfer(llvm::raw_ostream &OS, Arch Target,
                             const SEHTransfer &Transfer,
                             llvm::ArrayRef<std::string> Exits, int Indent) {
  assert(!Exits.empty() && Exits.size() == Transfer.Exits &&
         Exits.size() <= SEHTransfer::MaxExits && "one statement for each way");
  const std::string State = Transfer.state(), Resume = Transfer.resume();
  const bool Numbered = Exits.size() != 1;
  std::string Text =
      Target == Arch::X86
          ? "extern __attribute__((returns_twice)) int __cdecl "
            "__neverd_seh_save(int *, int, ...) __asm__(\"__setjmp3\");\n"
            "extern void __cdecl __neverd_seh_restore(void *, int) "
            "__asm__(\"_longjmp\");\n"
          : "extern __attribute__((returns_twice)) void "
            "__neverd_seh_save(void *) "
            "__asm__(\"RtlCaptureContext\");\n"
            "extern void __neverd_seh_restore(void *, void *) "
            "__asm__(\"RtlRestoreContext\");\n";
  if (!Transfer.Number)
    Text += sehTransferState(Target, Transfer);
  if (sehTransferCounts(Target, Transfer))
    Text +=
        (Transfer.Number ? "" : "volatile unsigned char ") + Resume + " = 0;\n";
  // A count of zero captures the current level without an unwind callback.
  const std::string Save =
      "__neverd_seh_save(" + State + (Target == Arch::X86 ? ", 0)" : ")");
  if (Numbered) {
    Text += Save + ";\n";
    for (const auto &[Way, Exit] : llvm::enumerate(Exits))
      Text += "if (" + Resume + " == " + std::to_string(Way + 1) + ") " + Exit +
              "\n";
  } else if (Target == Arch::X86) {
    Text += "if (" + Save + ") " + Exits.front() + "\n";
  } else {
    // Thumb's CBZ has a short forward range. Testing the exact resume
    // value keeps Clang from selecting an out-of-range CBZ across a large
    // group of outlined cleanups.
    Text += Save + ";\nif (" + Resume +
            (Target == Arch::ARM ? " == 1) " : ") ") + Exits.front() + "\n";
  }
  writeCIndentedSnippet(OS, ClangWinEH, Indent);
  writeCIndentedSnippet(OS, "{\n", Indent);
  writeCIndentedSnippet(OS, Text, Indent + 1);
  writeCIndentedSnippet(OS, "#endif\n", Indent);
}

/// Leaves the clause for \p Label in its parent, or by a return where that is
/// empty: way \p Way of \p Transfer.
inline void resumeSEHParent(llvm::raw_ostream &OS, Arch Target,
                            const SEHTransfer &Transfer, size_t Way,
                            llvm::StringRef Label, int Indent,
                            llvm::StringRef Note = {}) {
  OS << ClangWinEH;
  writeCIndentedSnippet(OS, sehTransferStatements(Target, Transfer, Way),
                        Indent);
  writeCIndentedSnippet(OS, Label.empty() ? "#else\nreturn" : "#else\ngoto ",
                        Indent);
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
