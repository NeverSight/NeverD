//===- COFFWin32StackReport.h - Win32 stack reports ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The CRT's stack-backed report saves the registers immediately after
/// memset. Its two callers of the local reset procedure observe its flags
/// and register preservation. Match the whole procedure before emitting it.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_COFFWIN32STACKREPORT_H
#define NEVERD_LIB_BACKEND_C_COFFWIN32STACKREPORT_H

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RuntimeProviders.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::c_stub {

struct Win32StackReport {
  va_t End;
  uint32_t ResetWord;
  bool SavesEBX;

  static std::optional<Win32StackReport> read(const BinaryImage &Image,
                                              va_t Entry) {
    if (Image.Format != BinaryFormat::COFF || Image.Arch != Arch::X86 ||
        Image.Bits != Bitness::Bits32 || Image.IsRelocatable || !Image.Base ||
        Entry < Image.Base || Entry > UINT32_MAX ||
        Image.functionHasBytePatch(Entry))
      return std::nullopt;
    va_t PC = Entry;
    const auto Match = [&](llvm::ArrayRef<uint8_t> Bytes) {
      const auto *Data = Image.readVA(PC, Bytes.size());
      if (!Data || llvm::ArrayRef(Data, Bytes.size()) != Bytes)
        return false;
      PC += Bytes.size();
      return true;
    };
    bool Valid = true;
    const auto Word = [&]() -> uint32_t {
      const auto *Data = Image.readVA(PC, sizeof(uint32_t));
      if (!Data) {
        Valid = false;
        return 0;
      }
      PC += sizeof(uint32_t);
      return llvm::support::endian::read32le(Data);
    };
    const auto Checked = [&](va_t Start) {
      return Valid && PC > Start && PC <= UINT32_MAX && Start >= Image.Base &&
             Image.isCodeRange(Start, PC - Start) &&
             !Image.hasBytePatchIn(Start, PC - Start);
    };
    const auto ImportCall = [&](llvm::StringRef Name) {
      if (!Match({0xff, 0x15}))
        return false;
      const auto Slot = Word();
      const auto *I = Image.findImportAt(Slot);
      return I && I->IATAddr == Slot && !I->IsDelayImport && I->Name == Name &&
             llvm::StringRef(I->Module).equals_insensitive("kernel32.dll") &&
             !Image.hasBytePatchIn(Slot, sizeof(uint32_t));
    };
    // Read a displacement only after consuming its call opcode.
    const auto Relative = [&]() {
      const auto Offset = Word();
      return static_cast<uint32_t>(PC) + Offset;
    };
    if (!Match({0x55, 0x8b, 0xec, 0x81, 0xec, 0x24, 3, 0, 0}))
      return std::nullopt;
    const bool EBX = Match({0x53});
    if ((!EBX && !Match({0x56})) || !Match({0x6a, 0x17}) ||
        !ImportCall("IsProcessorFeaturePresent") ||
        !Match({0x85, 0xc0, 0x74, 5, 0x8b, 0x4d, 8, 0xcd, 0x29, 0x6a, 3, 0xe8}))
      return std::nullopt;
    const auto Reset = Relative();
    if (!Match({0xc7, 4, 0x24, 0xcc, 2, 0, 0, 0x8d, 0x85, 0xdc, 0xfc, 0xff,
                0xff, 0x6a, 0, 0x50, 0xe8}))
      return std::nullopt;
    const auto Clear = Relative();
    // CONTEXT, its selectors, flags and the interrupted frame. In this
    // variant the saved ESP points at the return address.
    if (!Match({0x83, 0xc4, 12}))
      return std::nullopt;
    uint32_t Slot = 0u - 0x274;
    for (uint8_t ModRM : {0x85, 0x8d, 0x95, 0x9d, 0xb5, 0xbd}) {
      if (!Match({0x89, ModRM}) || Word() != Slot)
        return std::nullopt;
      Slot -= sizeof(uint32_t);
    }
    if (!Match({0x66, 0x8c, 0x95, 0xa4, 0xfd, 0xff, 0xff, 0x66, 0x8c, 0x8d,
                0x98, 0xfd, 0xff, 0xff}))
      return std::nullopt;
    for (uint8_t ModRM : {0x9d, 0x85, 0xa5, 0xad}) {
      if (!Match({0x66, 0x8c, ModRM}) || Word() != Slot)
        return std::nullopt;
      Slot -= sizeof(uint32_t);
    }
    if (!Match({0x9c, 0x8f, 0x85, 0x9c, 0xfd, 0xff, 0xff, 0x8b, 0x45,
                4,    0x89, 0x85, 0x94, 0xfd, 0xff, 0xff, 0x8d, 0x45,
                4,    0x89, 0x85, 0xa0, 0xfd, 0xff, 0xff, 0xc7, 0x85,
                0xdc, 0xfc, 0xff, 0xff, 1,    0,    1,    0,    0x8b,
                0x40, 0xfc, 0x6a, 0x50, 0x89, 0x85, 0x90, 0xfd, 0xff,
                0xff, 0x8d, 0x45, 0xa8, 0x6a, 0,    0x50, 0xe8}) ||
        Relative() != Clear ||
        !Match({0x8b, 0x45, 4, 0x83, 0xc4, 12,   0xc7, 0x45,
                0xa8, 0x15, 0, 0,    0x40, 0xc7, 0x45, 0xac,
                1,    0,    0, 0,    0x89, 0x45, 0xb4}) ||
        !ImportCall("IsDebuggerPresent"))
      return std::nullopt;
    if (!(EBX ? Match({0x6a, 0, 0x8d, 0x58, 0xff, 0xf7, 0xdb})
              : Match({0x8b, 0xf0})) ||
        !Match({0x8d, 0x45, 0xa8, 0x89, 0x45, 0xf8, 0x8d, 0x85, 0xdc, 0xfc,
                0xff, 0xff}) ||
        !(EBX ? Match({0x1a, 0xdb, 0x89, 0x45, 0xfc, 0xfe, 0xc3})
              : Match({0x6a, 0, 0x89, 0x45, 0xfc})) ||
        !ImportCall("SetUnhandledExceptionFilter") ||
        !Match({0x8d, 0x45, 0xf8, 0x50}) ||
        !ImportCall("UnhandledExceptionFilter") || !Match({0x85, 0xc0, 0x75}) ||
        !(EBX ? Match({12, 0x84, 0xdb, 0x75, 8})
              : Match({13, 0x83, 0xfe, 1, 0x74, 8})) ||
        !Match({0x6a, 3, 0xe8}) || Relative() != Reset ||
        !Match({0x59, static_cast<uint8_t>(EBX ? 0x5b : 0x5e), 0xc9, 0xc3}) ||
        !Checked(Entry))
      return std::nullopt;
    const auto End = PC;
    PC = Clear;
    if (!Match({0xff, 0x25}))
      return std::nullopt;
    const auto Thunk = Word();
    const auto *I = Image.findImportAt(Thunk);
    if (!Checked(Clear) || !I || I->IATAddr != Thunk || I->IsDelayImport ||
        I->Name != "memset" ||
        !coff_loader::isX86MemoryCleanupProvider(I->Module) ||
        Image.hasBytePatchIn(Thunk, sizeof(uint32_t)))
      return std::nullopt;
    PC = Reset;
    if (!(EBX ? Match({0x83, 0x25}) : Match({0xc7, 5})))
      return std::nullopt;
    const auto Address = Word();
    const auto *Data = Image.getSectionFor(Address);
    if (!(EBX ? Match({0, 0xc3}) : Match({0, 0, 0, 0, 0xc3})) ||
        !Checked(Reset) || Address < Image.Base || Address > UINT32_MAX - 3 ||
        Address % 4 || !Data || Data != Image.getSectionFor(Address + 3) ||
        !Data->isReadable() || !Data->isWritable() || Data->isExecutable() ||
        Image.findImportAt(Address) ||
        Image.hasBytePatchIn(Address, sizeof(uint32_t)))
      return std::nullopt;
    return Win32StackReport{End, Address, EBX};
  }

  std::string writeOriginal(llvm::raw_ostream &OS, llvm::StringRef Name,
                            llvm::StringRef Type, llvm::StringRef Image,
                            va_t Base) const {
    OS << "extern uint8_t " << Image << "[];\n";
    return write(OS, Name, Type,
                 Image.str() + "+" + std::to_string(ResetWord - Base));
  }

  // Do not call a C rendition of the one-store helper. It may change
  // EAX, ECX, EDX or the flags, including on the path returning to C.
  std::string write(llvm::raw_ostream &OS, llvm::StringRef Name,
                    llvm::StringRef Type, llvm::StringRef Storage) const {
    const std::string Decl =
        Type.str() + " " + Name.str() + "(" + Type.str() + " arg0)";
    OS << "#if !defined(__i386__) || !defined(_WIN32)\n"
          "#error \"Win32 stack report requires x86 Windows\"\n#endif\n"
          "__attribute__((naked)) "
       << Decl
       << " {\n"
          "    __asm__(\"pushl %ebp\\n\\tmovl %esp, %ebp\\n\\tsubl $0x324, "
          "%esp\\n\\t"
       << (SavesEBX ? "pushl %ebx" : "pushl %esi") << "\\n\\t\"\n";
    auto Line = [&](llvm::StringRef Code) {
      OS << "            \"" << Code << "\\n\\t\"\n";
    };
    Line("pushl $23\\n\\tcalll _IsProcessorFeaturePresent@4");
    Line("testl %eax, %eax\\n\\tje 1f\\n\\tmovl 8(%ebp), %ecx\\n\\tint $0x29");
    Line("1: pushl $3\\n\\tcalll 3f\\n\\tmovl $0x2cc, (%esp)");
    Line("leal -0x324(%ebp), %eax\\n\\tpushl $0\\n\\tpushl %eax");
    Line("calll _memset\\n\\taddl $12, %esp");
    Line("movl %eax, -0x274(%ebp)\\n\\tmovl %ecx, -0x278(%ebp)");
    Line("movl %edx, -0x27c(%ebp)\\n\\tmovl %ebx, -0x280(%ebp)");
    Line("movl %esi, -0x284(%ebp)\\n\\tmovl %edi, -0x288(%ebp)");
    Line("movw %ss, -0x25c(%ebp)\\n\\tmovw %cs, -0x268(%ebp)");
    Line("movw %ds, -0x28c(%ebp)\\n\\tmovw %es, -0x290(%ebp)");
    Line("movw %fs, -0x294(%ebp)\\n\\tmovw %gs, -0x298(%ebp)");
    Line("pushfl\\n\\tpopl -0x264(%ebp)\\n\\tmovl 4(%ebp), %eax");
    Line("movl %eax, -0x26c(%ebp)\\n\\tleal 4(%ebp), %eax");
    Line("movl %eax, -0x260(%ebp)\\n\\tmovl $0x10001, -0x324(%ebp)");
    Line("movl -4(%eax), %eax\\n\\tpushl $0x50\\n\\tmovl %eax, -0x270(%ebp)");
    Line("leal -0x58(%ebp), %eax\\n\\tpushl $0\\n\\tpushl %eax\\n\\tcalll "
         "_memset");
    Line("movl 4(%ebp), %eax\\n\\taddl $12, %esp\\n\\tmovl $0x40000015, "
         "-0x58(%ebp)");
    Line("movl $1, -0x54(%ebp)\\n\\tmovl %eax, -0x4c(%ebp)\\n\\tcalll "
         "_IsDebuggerPresent@0");
    Line(SavesEBX ? "pushl $0\\n\\tleal -1(%eax), %ebx\\n\\tnegl %ebx"
                  : "movl %eax, %esi");
    Line("leal -0x58(%ebp), %eax\\n\\tmovl %eax, -8(%ebp)\\n\\tleal "
         "-0x324(%ebp), %eax");
    Line(SavesEBX ? "sbbb %bl, %bl\\n\\tmovl %eax, -4(%ebp)\\n\\tincb %bl"
                  : "pushl $0\\n\\tmovl %eax, -4(%ebp)");
    Line("calll _SetUnhandledExceptionFilter@4\\n\\tleal -8(%ebp), "
         "%eax\\n\\tpushl %eax");
    Line("calll _UnhandledExceptionFilter@4\\n\\ttestl %eax, %eax\\n\\tjne 2f");
    Line(SavesEBX ? "testb %bl, %bl\\n\\tjne 2f" : "cmpl $1, %esi\\n\\tje 2f");
    Line("pushl $3\\n\\tcalll 3f\\n\\tpopl %ecx");
    Line(SavesEBX ? "2: popl %ebx" : "2: popl %esi");
    Line("leave\\n\\tretl");
    OS << "            \"3: " << (SavesEBX ? "andl" : "movl") << " $0, _"
       << Storage << "\\n\\tretl\");\n}\n";
    return Decl;
  }
};
} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_COFFWIN32STACKREPORT_H
