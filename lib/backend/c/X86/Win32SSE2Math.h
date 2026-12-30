//===- Win32SSE2Math.h - i386 UCRT scalar math in XMM0 ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Project the register transport used by the Win32 precise log and exp
/// imports. The imported routine still performs the floating-point operation.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_X86_WIN32SSE2MATH_H
#define NEVERD_LIB_BACKEND_C_X86_WIN32SSE2MATH_H

#include "../CIdentifier.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/Support/raw_ostream.h"

#include <string>

namespace neverd::c_stub {

inline constexpr unsigned XMMBytes = 16;

inline bool isWin32SSE2MathName(llvm::StringRef Name) {
  return Name == "_libm_sse2_log_precise" || Name == "_libm_sse2_exp_precise";
}

/// Both projections must identify the same loader-owned slot, including
/// when the source address names its executable import thunk. A DLL name
/// alone cannot establish that a same-named function is this import.
inline const Import *win32SSE2MathImport(const BinaryImage *Image,
                                         llvm::StringRef Name, va_t Address) {
  if (!Image || Image->Arch != Arch::X86 ||
      Image->abiFormat() != BinaryFormat::COFF || !Address ||
      !isWin32SSE2MathName(Name))
    return nullptr;
  const Import *Entry = Image->findImportAt(Address);
  if (!Entry || Entry->Name != Name || !Entry->IATAddr ||
      Entry->IsDelayImport || !coff_loader::isUCRTMathProvider(Entry->Module))
    return nullptr;
  for (const Import &Other : Image->Imports)
    if (&Other != Entry &&
        (Other.Name == Name || Other.IATAddr == Entry->IATAddr))
      return nullptr;
  return Entry;
}

struct Win32SSE2Math {
  std::string Vector;
  std::string Callee;

  /// A pure import jump passes both lanes unchanged, even if no ordinary
  /// stack argument or integer result was recovered for its body.
  void writeThunk(llvm::raw_ostream &OS, llvm::StringRef Name) const {
    OS << Vector << " __attribute__((target(\"sse2\"))) "
       << "__attribute__((vectorcall)) " << Name << "(" << Vector
       << " value) {\n    return " << Callee << "(value);\n}\n";
  }
};

/// An i386 integer of the same size as a vector uses a different ABI.
/// Bit-cast at the import boundary. Give the private adapter a distinct
/// assembler label so an out-of-line copy at -O0 cannot call itself.
inline Win32SSE2Math writeWin32SSE2Math(llvm::raw_ostream &OS,
                                        CProjectionIdentifierAllocator &Names,
                                        llvm::StringRef Name,
                                        bool LowHalfOnly) {
  const std::string Vector = Names.allocate(("neverd_xmm" + Name).str());
  const std::string Callee = Names.allocate(("neverd" + Name).str());
  const std::string Adapter = Names.allocate(("neverd_call" + Name).str());
  const auto Symbol = [](llvm::StringRef CName) {
    return symbolOfCName(CName, BinaryFormat::COFF, Arch::X86);
  };
  OS << "typedef uint64_t " << Vector << " __attribute__((vector_size("
     << XMMBytes << ")));\nextern " << Vector << " __attribute__((vectorcall)) "
     << Callee << "(" << Vector << ") __asm__(\"" << Symbol(Name) << "\");\n";
  // The default i686 target can lower even a vectorcall vector through
  // general registers and a hidden result buffer. Enable XMM transport in
  // the adapter only, leaving the caller's floating-point mode unchanged.
  const std::string Signature =
      std::string("static inline __attribute__((target(\"sse2\"))) ") +
      (LowHalfOnly ? "uint64_t " : "unsigned _BitInt(128) ") + Name.str() +
      "(unsigned _BitInt(128) bits)";
  OS << Signature << " __asm__(\"" << Symbol(Adapter) << "\");\n"
     << Signature << " {\n    return " << (LowHalfOnly ? "(uint64_t)" : "")
     << "__builtin_bit_cast(unsigned _BitInt(128), " << Callee
     << "(__builtin_bit_cast(" << Vector << ", bits)));\n}\n";
  return {Vector, Callee};
}
} // namespace neverd::c_stub

#endif
