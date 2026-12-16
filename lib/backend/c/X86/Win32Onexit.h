//===- Win32Onexit.h - Win32 CRT onexit entry ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Emit the verified initializer and the second frame after INT3.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_X86_WIN32ONEXIT_H
#define NEVERD_LIB_BACKEND_C_X86_WIN32ONEXIT_H

#include "../COFFWin32StackReport.h"

#include "neverd/ir/med/X86/I386Onexit.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::c_stub {

struct Win32Onexit {
  I386Onexit Code;
  std::string Query;
  std::string Report;

  static std::optional<Win32Onexit> read(const BinaryImage &Image, va_t Entry) {
    const auto Init = readI386Onexit(Image, Entry);
    if (!Init || !Win32StackReport::read(Image, Init->Report))
      return std::nullopt;
    return Win32Onexit{*Init, "sub_" + llvm::utohexstr(Init->Query),
                       "sub_" + llvm::utohexstr(Init->Report)};
  }

  // Preserve both frames. On resumption the filter can see the saved ESI,
  // caller EBP and return PC. Calling a C helper here would move all three.
  void write(llvm::raw_ostream &OS, llvm::StringRef Declaration,
             llvm::StringRef Backing, va_t Base, va_t Pad = 0) const {
    const auto At = [&](va_t Address) {
      return "_" + Backing.str() + "+" + std::to_string(Address - Base + Pad);
    };
    OS << "#if !defined(__i386__) || !defined(_WIN32)\n"
          "#error \"Win32 onexit entry requires x86 Windows\"\n#endif\n"
          "__attribute__((naked)) "
       << Declaration
       << " {\n"
          "    __asm__(\"pushl %ebp\\n\\tmovl %esp, %ebp\\n\\t\"\n";
    auto Line = [&](llvm::StringRef S) {
      OS << "            \"" << S << "\\n\\t\"\n";
    };
    Line("cmpb $0, " + At(Code.Flag));
    Line("je 1f\\n\\tmovb $1, %al\\n\\tpopl %ebp\\n\\tretl");
    Line("1: pushl %esi\\n\\tmovl 8(%ebp), %esi\\n\\ttestl %esi, %esi");
    Line("je 2f\\n\\tcmpl $1, %esi\\n\\tjne 7f");
    Line("2: calll _" + Query);
    Line("testl %eax, %eax\\n\\tje 4f\\n\\ttestl %esi, %esi\\n\\tjne 4f");
    Line("pushl $" + At(Code.Table));
    Line("calll __initialize_onexit_table\\n\\tpopl %ecx");
    Line("testl %eax, %eax\\n\\tjne 3f");
    Line("pushl $" + At(Code.Table + 12));
    Line("calll __initialize_onexit_table\\n\\tpopl %ecx");
    Line("testl %eax, %eax\\n\\tje 5f");
    Line("3: xorb %al, %al\\n\\tjmp 6f");
    Line("4: orl $-1, %ecx");
    for (unsigned I = 0; I != 6; ++I)
      Line("movl %ecx, " + At(Code.Table + I * sizeof(uint32_t)));
    Line("5: movb $1, " + At(Code.Flag));
    Line("movb $1, %al\\n6: popl %esi\\n\\tpopl %ebp\\n\\tretl");
    Line("7: pushl $5\\n\\tcalll _" + Report);
    Line("int3\\n\\tpushl %ebp\\n\\tmovl %esp, %ebp");
    Line("calll _" + Query);
    Line("testl %eax, %eax\\n\\tjne 8f\\n\\tcmpl $1, 12(%ebp)\\n\\tjne 8f");
    Line("pushl 16(%ebp)\\n\\tmovl 20(%ebp), %ecx\\n\\tpushl %eax");
    Line("pushl 8(%ebp)\\n\\tcalll *___guard_check_icall_fptr");
    Line("calll *20(%ebp)");
    Line("8: pushl 28(%ebp)\\n\\tpushl 24(%ebp)\\n\\tcalll __seh_filter_dll");
    OS << "            \"popl %ecx\\n\\tpopl %ecx\\n\\tpopl "
          "%ebp\\n\\tretl\");\n}\n";
  }
};

} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_X86_WIN32ONEXIT_H
