//===- X86ScalarSystem.h - Scalar MSR and port C expressions -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Typed scalar operations in function bodies, compiler selection once per
/// operation in the translation unit. Shared by HighC and LLVM C.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_X86SCALARSYSTEM_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_X86SCALARSYSTEM_H

#include "neverd/backend/llvm/X86/X86ScalarSystemNative.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

namespace neverd {
struct HighExpr;

X86ScalarSystemNative highX86ScalarSystemPlan(Arch TheArch,
                                              const HighExpr &Call);

inline std::string
renderX86ScalarSystemExpression(const X86ScalarSystemNative &P,
                                const std::vector<std::string> &Arguments) {
  if (Arguments.size() != P.arguments())
    throw std::invalid_argument("invalid scalar x86 system operand count");
  return std::string(P.Microsoft) + "(" + Arguments[0] +
         (P.Write ? ", " + Arguments[1] : "") + ")";
}

/// The intrinsic spelling is also the spelling in the source view. Do not
/// substitute the platform header's inline implementation on a GNU compiler:
/// its memory effects need not match ours. Capture each operand once, at its
/// native width, even when a 64-bit input is consumed as two halves.
class X86ScalarSystemUses {
  std::array<bool, X86ScalarSystemNativeInventory.size()> Used{};

  /// A function parameter can require its own stack slot even with
  /// always_inline at -O0. Bind the GNU operands directly instead. The
  /// statement expression owns only real outputs and the single captured
  /// input of a split write, and never evaluates an operand twice.
  static void writeFallback(llvm::raw_ostream &OS,
                            const X86ScalarSystemNative &P,
                            llvm::StringRef Type, llvm::StringRef Macro) {
    OS << "#pragma push_macro(\"" << Macro << "\")\n#undef " << Macro
       << "\n#define " << Macro << (P.Write ? "(s, v)" : "(s)")
       << " __extension__ ({ \\\n    ";
    if (P.Port) {
      if (!P.Write)
        OS << Type << " __neverd_port; \\\n    ";
      // Data is always operand zero, independent of the assembler dialect.
      OS << "__asm__ volatile(\"{" << P.Mnemonic
         << (P.Write ? " %0, %1|out %1, %0}" : " %1, %0|in %0, %1}") << "\" ";
      if (P.Write)
        OS << ": : \"a\"((" << Type << ")(v)), ";
      else
        OS << ": \"=a\"(__neverd_port) : ";
      OS << "\"Nd\"((uint16_t)(s)) : \"memory\");";
      if (!P.Write)
        OS << " \\\n    __neverd_port;";
    } else if (P.Write) {
      OS << "uint64_t __neverd_msr = (uint64_t)(v); \\\n    "
            "__asm__ volatile(\"wrmsr\" : : \"c\"((uint32_t)(s)), "
            "\"a\"((uint32_t)__neverd_msr), "
            "\"d\"((uint32_t)(__neverd_msr >> 32)) : \"memory\");";
    } else {
      OS << "uint32_t __neverd_lo, __neverd_hi; \\\n    "
            "__asm__ volatile(\"rdmsr\" : \"=a\"(__neverd_lo), "
            "\"=d\"(__neverd_hi) : \"c\"((uint32_t)(s)) : \"memory\"); \\\n    "
            "((uint64_t)__neverd_hi << 32) | __neverd_lo;";
    }
    OS << " \\\n})\n";
  }

  static void writeAdapter(llvm::raw_ostream &OS,
                           const X86ScalarSystemNative &P) {
    const std::string Type = "uint" + std::to_string(8 * P.Bytes) + "_t";
    const char *Name = P.Microsoft;
    const auto Stem = llvm::StringRef(Name).drop_front(2);
    const auto Args = P.Write ? "(selector, value)" : "(selector)";
    const auto Macro = "NEVERD_X86_GNU_" + Stem.upper();
    writeFallback(OS, P, Type, Macro);
    // Resolve header intrinsics and any caller-supplied dispatch before
    // shadowing the intrinsic spelling for the generated function bodies.
    OS << "#pragma push_macro(\"" << Name << "\")\n"
       << "#ifdef NEVERD_X86_SCALAR_SYSTEM\n"
       << "#ifndef NEVERD_X86_IMPL_" << Stem.upper() << "\n"
       << "#define NEVERD_X86_IMPL_" << Stem.upper() << "\n"
       << "static NEVERD_X86_SCALAR_INLINE " << (P.Write ? "void" : Type)
       << " neverd_" << Stem << "(" << (P.Port ? "uint16_t" : "uint32_t")
       << " selector";
    if (P.Write)
      OS << ", " << Type << " value";
    OS << ") {\n    " << (P.Write ? "" : "return ")
       << "NEVERD_X86_SCALAR_SYSTEM(" << P.Builtin << Args << ", " << Name
       << Args << ",\n        " << Macro << Args << ");\n}\n#endif\n"
       << "#undef " << Name << "\n#define " << Name << " neverd_" << Stem
       << "\n#else\n#undef " << Name << "\n#define " << Name << " " << Macro
       << "\n#endif\n";
  }

public:
  void add(const X86ScalarSystemNative &P) {
    for (size_t I = 0; I < Used.size(); ++I) {
      const auto &Op = X86ScalarSystemNativeInventory[I];
      if (Op.Id == P.Id && Op.Bytes == P.Bytes) {
        Used[I] = true;
        return;
      }
    }
  }

  void writeBegin(llvm::raw_ostream &OS) const {
    bool First = true;
    for (size_t I = 0; I < Used.size(); ++I) {
      if (!Used[I])
        continue;
      if (First)
        OS << "#pragma push_macro(\"NEVERD_X86_SCALAR_SYSTEM\")\n"
              "#ifndef NEVERD_X86_SCALAR_SYSTEM\n"
              "#if defined(__has_builtin)\n#if ";
      else
        OS << " && ";
      OS << "__has_builtin(" << X86ScalarSystemNativeInventory[I].Builtin
         << ")";
      First = false;
    }
    if (First)
      return;
    // This is an instruction, not an extra call with another outgoing
    // argument area. Keep it in its caller even in a no-inline build.
    OS << "\n#define NEVERD_X86_SCALAR_SYSTEM(native, msvc, ...) native\n"
          "#endif\n#endif\n"
          "#if !defined(NEVERD_X86_SCALAR_SYSTEM) && defined(_MSC_VER) "
          "&& !defined(__clang__)\n"
          "#define NEVERD_X86_SCALAR_SYSTEM(native, msvc, ...) msvc\n"
          "#endif\n#endif\n"
          "#pragma push_macro(\"NEVERD_X86_SCALAR_INLINE\")\n"
          "#undef NEVERD_X86_SCALAR_INLINE\n"
          "#if defined(_MSC_VER)\n"
          "#define NEVERD_X86_SCALAR_INLINE __forceinline\n"
          "#else\n"
          "#define NEVERD_X86_SCALAR_INLINE __inline "
          "__attribute__((__always_inline__))\n"
          "#endif\n";
    for (size_t I = 0; I < Used.size(); ++I)
      if (Used[I])
        writeAdapter(OS, X86ScalarSystemNativeInventory[I]);
    OS << "#pragma pop_macro(\"NEVERD_X86_SCALAR_INLINE\")\n"
          "#pragma pop_macro(\"NEVERD_X86_SCALAR_SYSTEM\")\n\n";
  }

  void writeEnd(llvm::raw_ostream &OS) const {
    for (size_t I = 0; I < Used.size(); ++I) {
      if (!Used[I])
        continue;
      const llvm::StringRef Name = X86ScalarSystemNativeInventory[I].Microsoft;
      OS << "#pragma pop_macro(\"" << Name << "\")\n"
         << "#pragma pop_macro(\"NEVERD_X86_GNU_" << Name.drop_front(2).upper()
         << "\")\n";
    }
  }
};

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_X86SCALARSYSTEM_H
