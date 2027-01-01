//===- I386Regparm.h - C register prefix for i386 words -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_I386REGPARM_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_I386REGPARM_H

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <stdexcept>

namespace neverd {

// fastcall passes the first word in ECX. With exactly one word there
// are no stack arguments for the callee to pop.
inline constexpr llvm::StringLiteral I386ECXConvention =
    "__attribute__((fastcall)) ";

// These helpers all take their address in ESI. Neither regparm nor fastcall
// can express that ABI. Match the operands and clobbers of atomic64_32.h
// without defining a second function with the assembly helper's link name.
inline void writeI386Atomic64Write(llvm::raw_ostream &OS,
                                   llvm::StringRef Name) {
  llvm::StringRef Op = Name;
  if (!Op.consume_front("atomic64_") ||
      (!Op.consume_back("_cx8") && !Op.consume_back("_386")))
    throw std::invalid_argument("Invalid i386 atomic64 helper");
  constexpr llvm::StringLiteral Inline =
      "extern __inline__ __attribute__((__gnu_inline__, __always_inline__)) ";
  if (Op == "add_unless") {
    // EDX:EAX holds the addend, EDI:ECX the comparison. Only EAX is a
    // result, but the call can overwrite all four input registers.
    OS << Inline << "uint32_t " << Name
       << "(uint32_t address, uint32_t low, uint32_t high, "
          "uint32_t unless_low, uint32_t unless_high) {\n"
          "    __asm__ volatile(\"call "
       << Name
       << "\" : \"+a\"(low), \"+d\"(high), \"+c\"(unless_low), "
          "\"+D\"(unless_high) "
          ": \"S\"(address) : \"cc\", \"memory\");\n"
          "    return low;\n}\n";
    return;
  }
  if (Name == "atomic64_inc_386" || Name == "atomic64_dec_386") {
    OS << Inline << "void " << Name << "(uint32_t address) {\n"
       << "    __asm__ volatile(\"call " << Name
       << "\" : : \"S\"(address) : \"eax\", \"ecx\", \"edx\", \"cc\", "
          "\"memory\");\n}\n";
    return;
  }
  const bool Word = Op == "inc_not_zero";
  if (Word || Op == "inc_return" || Op == "dec_return" ||
      Op == "dec_if_positive") {
    const char *Type = Word ? "uint32_t" : "uint64_t";
    OS << Inline << Type << " " << Name << "(uint32_t address) {\n"
       << "    " << Type << " result;\n"
       << "    __asm__ volatile(\"call " << Name
       << "\" : " << (Word ? "\"=&a\"" : "\"=&A\"")
       << "(result) : \"S\"(address) : " << (Word ? "\"edx\", " : "")
       << "\"ecx\", \"cc\", \"memory\");\n"
       << "    return result;\n}\n";
    return;
  }

  const bool Set = Op == "set";
  if (!Set && Op != "xchg")
    throw std::invalid_argument("Invalid i386 atomic64 helper");
  OS << Inline << (Set ? "void " : "uint64_t ") << Name
     << "(uint32_t address, uint32_t low, uint32_t high) {\n";
  if (!Set)
    OS << "    uint64_t previous;\n";
  OS << "    __asm__ volatile(\"call " << Name
     << "\" : " << (Set ? "" : "\"=&A\"(previous) ")
     << ": \"S\"(address), \"b\"(low), \"c\"(high) : "
     << (Set ? "\"eax\", \"edx\", " : "") << "\"cc\", \"memory\");\n";
  if (!Set)
    OS << "    return previous;\n";
  OS << "}\n";
}

inline llvm::StringRef i386RegparmAttribute(unsigned Prefix) {
  switch (Prefix) {
  case 0:
    return "__attribute__((regparm(0))) ";
  case 1:
    return "__attribute__((regparm(1))) ";
  case 2:
    return "__attribute__((regparm(2))) ";
  default:
    throw std::invalid_argument("Invalid shortened i386 register prefix");
  }
}

inline llvm::StringRef i386RegparmAttribute(llvm::StringRef Value,
                                            unsigned Parameters) {
  unsigned Prefix;
  if (Value.getAsInteger(10, Prefix) || Prefix >= Parameters)
    throw std::invalid_argument("Invalid i386 register/stack boundary");
  return i386RegparmAttribute(Prefix);
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_I386REGPARM_H
