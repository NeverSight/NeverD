//===- COFFWin32RegistrationPrologue.h - CRT frame setup ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A caller extracts the two argument slots of __SEH_prolog4 into its own
/// registration frame. Neither an ordinary C return nor alloca can express
/// the stack and frame pointers the continuation sees.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_COFFWIN32REGISTRATIONPROLOGUE_H
#define NEVERD_LIB_BACKEND_C_COFFWIN32REGISTRATIONPROLOGUE_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::c_stub {
struct Win32RegistrationPrologue {
  static constexpr unsigned Size = 69;
  uint32_t Cookie;
  uint32_t Translate;
  uint32_t Check;

  static std::optional<Win32RegistrationPrologue> read(const BinaryImage &Image,
                                                       va_t Entry) {
    if (Image.Format != BinaryFormat::COFF || Image.Arch != Arch::X86 ||
        Image.Bits != Bitness::Bits32 || !Image.Base || Entry < Image.Base ||
        Entry > UINT32_MAX - Size)
      return std::nullopt;
    const auto Code = [&](uint32_t Addr, unsigned Length) -> const uint8_t * {
      if (Addr < Image.Base || Addr > UINT32_MAX - Length ||
          !Image.isCodeRange(Addr, Length) || Image.functionHasBytePatch(Addr))
        return nullptr;
      return Image.readVA(Addr, Length);
    };
    const auto Match = [](const uint8_t *P, llvm::ArrayRef<uint8_t> Bytes) {
      return llvm::ArrayRef(P, Bytes.size()) == Bytes;
    };
    const auto Word = [](const uint8_t *P) {
      return llvm::support::endian::read32le(P);
    };
    const auto *P = Code(Entry, Size);
    if (!P || P[0] != 0x68 ||
        !Match(P + 5, {0x64, 0xff, 0x35, 0,    0,    0,    0,    0x8b, 0x44,
                       0x24, 0x10, 0x89, 0x6c, 0x24, 0x10, 0x8d, 0x6c, 0x24,
                       0x10, 0x2b, 0xe0, 0x53, 0x56, 0x57, 0xa1}) ||
        !Match(P + 34, {0x31, 0x45, 0xfc, 0x33, 0xc5, 0x50, 0x89, 0x65, 0xe8,
                        0xff, 0x75, 0xf8, 0x8b, 0x45, 0xfc, 0xc7, 0x45, 0xfc,
                        0xfe, 0xff, 0xff, 0xff, 0x89, 0x45, 0xf8, 0x8d, 0x45,
                        0xf0, 0x64, 0xa3, 0,    0,    0,    0,    0xc3}))
      return std::nullopt;
    const uint32_t Cookie = Word(P + 30);
    const Section *Data = Image.getSectionFor(Cookie);
    if (!Data || Cookie < Image.Base || Cookie % 4 || Cookie > UINT32_MAX - 4 ||
        !Data->isReadable() || !Data->isWritable() || Data->isExecutable() ||
        Image.getSectionFor(Cookie + 3) != Data)
      return std::nullopt;

    // The installed handler takes four stack arguments. Prove the call
    // order and the identity of the cookie for the handler and its callback.
    const uint32_t Handler = Word(P + 1);
    const auto *H = Code(Handler, 47);
    if (!H ||
        !Match(H, {0x55, 0x8b, 0xec, 0x56, 0x8b, 0x75, 8, 0xff, 0x36, 0xe8}) ||
        !Match(H + 14, {0xff, 0x75, 0x14, 0x89, 6, 0xff, 0x75, 0x10, 0xff, 0x75,
                        12, 0x56, 0x68}) ||
        H[31] != 0x68 || Word(H + 32) != Cookie || H[36] != 0xe8 ||
        !Match(H + 41, {0x83, 0xc4, 0x1c, 0x5e, 0x5d, 0xc3}) ||
        Image.functionHasBytePatch(Handler + 3))
      return std::nullopt;
    const uint32_t Common = Handler + 41 + Word(H + 37);
    const auto *Thunk = Code(Common, 6);
    if (!Thunk || !Match(Thunk, {0xff, 0x25}))
      return std::nullopt;
    const Import *Target = Image.findImportAt(Word(Thunk + 2));
    if (!Target || Target->IATAddr != Word(Thunk + 2) ||
        Target->Name != "_except_handler4_common" ||
        !llvm::StringRef(Target->Module).equals_insensitive("vcruntime140.dll"))
      return std::nullopt;
    const uint32_t Translate = Handler + 14 + Word(H + 10);
    const uint32_t Check = Word(H + 27);
    const auto *C = Code(Check, 14);
    if (!C || !Match(C, {0x3b, 0x0d}) || Word(C + 2) != Cookie ||
        !Match(C + 6, {0x75, 1, 0xc3, 0xe9}) ||
        !Code(Check + 14 + Word(C + 10), 1) || !Code(Translate, 1))
      return std::nullopt;
    return Win32RegistrationPrologue{Cookie, Translate, Check};
  }

  // The C translator takes its ECX input before its stack word. The checker
  // takes its ECX input as a single C argument. Keep both conversions local to
  // the system callbacks. A direct C call to the frame builder is invalid.
  static std::string write(llvm::raw_ostream &OS, llvm::StringRef Name,
                           llvm::StringRef Type, llvm::StringRef Storage,
                           llvm::StringRef TranslateName,
                           llvm::StringRef CheckName) {
    const std::string Handler = "neverd_handler4_" + Name.str();
    const std::string Callback = "neverd_cookie4_" + Name.str();
    const std::string Decl = Type.str() + " " + Name.str() + "(" + Type.str() +
                             " arg0, " + Type.str() + " arg1)";
    OS << "#if !defined(__i386__) || !defined(_WIN32)\n"
          "#error \"Win32 registration requires x86 Windows\"\n#endif\n"
          "__attribute__((used,naked)) static void "
       << Callback
       << "(void) {\n"
          "    __asm__(\"pushal\\n\\tpushl %ecx\\n\\tcalll _"
       << CheckName
       << "\\n\\tleal 4(%esp), %esp\\n\\tpopal\\n\\tretl\");\n}\n"
          "__attribute__((used,naked)) static uint32_t "
       << Handler
       << "(uint32_t record, uint32_t frame, uint32_t context, uint32_t "
          "dispatcher) {\n"
          "    __asm__(\".safeseh _"
       << Handler
       << "\\n\\tpushl %ebp\\n\\tmovl %esp, %ebp\\n\\tpushl %esi\\n\\t\"\n"
          "            \"movl 8(%ebp), %esi\\n\\tpushl (%esi)\\n\\tpushl "
          "%ecx\\n\\tcalll _"
       << TranslateName
       << "\\n\\t\"\n"
          "            \"addl $4, %esp\\n\\tpushl 20(%ebp)\\n\\tmovl %eax, "
          "(%esi)\\n\\tpushl 16(%ebp)\\n\\t\"\n"
          "            \"pushl 12(%ebp)\\n\\tpushl %esi\\n\\tpushl $_"
       << Callback << "\\n\\tpushl $_" << Storage
       << "\\n\\t\"\n"
          "            \"calll __except_handler4_common\\n\\taddl $28, "
          "%esp\\n\\tpopl %esi\\n\\tpopl %ebp\\n\\tretl\");\n}\n"
          "__attribute__((naked)) "
       << Decl
       << " {\n"
          "    __asm__(\"pushl $_"
       << Handler
       << "\\n\\tpushl %fs:0\\n\\tmovl 16(%esp), %eax\\n\\t\"\n"
          "            \"movl %ebp, 16(%esp)\\n\\tleal 16(%esp), "
          "%ebp\\n\\tsubl %eax, %esp\\n\\t\"\n"
          "            \"pushl %ebx\\n\\tpushl %esi\\n\\tpushl %edi\\n\\tmovl _"
       << Storage
       << ", %eax\\n\\t\"\n"
          "            \"xorl %eax, -4(%ebp)\\n\\txorl %ebp, %eax\\n\\tpushl "
          "%eax\\n\\tmovl %esp, -24(%ebp)\\n\\t\"\n"
          "            \"pushl -8(%ebp)\\n\\tmovl -4(%ebp), %eax\\n\\tmovl "
          "$-2, -4(%ebp)\\n\\t\"\n"
          "            \"movl %eax, -8(%ebp)\\n\\tleal -16(%ebp), "
          "%eax\\n\\tmovl %eax, %fs:0\\n\\tretl\");\n}\n";
    return Decl;
  }
};
} // namespace neverd::c_stub
#endif
