//===- COFFWin32ContextReport.h - Win32 CRT reports    --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// An x86 CRT report stores the registers as the feature query left them.
/// C cannot express a call returning EAX, ECX, EDX and the caller's frame.
/// Check the whole routine, including both exits, before using a bridge.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_COFFWIN32CONTEXTREPORT_H
#define NEVERD_LIB_BACKEND_C_COFFWIN32CONTEXTREPORT_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::c_stub {
struct Win32ContextReport {
  va_t End;
  uint32_t Frame;
  uint32_t Eax;
  uint32_t Record;
  uint32_t Info;
  uint32_t Submit;
  uint32_t Cookies[2] = {};
  unsigned Args;

  // Consume verified x86 instructions and resolve their absolute operands
  // separately. No instruction length or address comes from the C names.
  static std::optional<Win32ContextReport> read(const BinaryImage &Image,
                                                va_t Entry, unsigned Args) {
    if (Image.Format != BinaryFormat::COFF || Image.Arch != Arch::X86 ||
        Image.Bits != Bitness::Bits32 || !Image.Base || Entry < Image.Base ||
        Entry > UINT32_MAX || (Args != 0 && Args != 1 && Args != 3))
      return std::nullopt;
    va_t PC = Entry;
    const auto Match = [&](llvm::ArrayRef<uint8_t> Bytes) {
      const auto *Data = Image.readVA(PC, Bytes.size());
      if (!Data || llvm::ArrayRef(Data, Bytes.size()) != Bytes)
        return false;
      PC += Bytes.size();
      return true;
    };
    bool Complete = true;
    const auto Word = [&]() -> uint32_t {
      const auto *Data = Image.readVA(PC, sizeof(uint32_t));
      if (!Data) {
        Complete = false;
        return 0;
      }
      PC += sizeof(uint32_t);
      return llvm::support::endian::read32le(Data);
    };
    if (!Match({0x55, 0x8b, 0xec, 0x81, 0xec}) ||
        Image.functionHasBytePatch(Entry))
      return std::nullopt;
    Win32ContextReport R{};
    R.Args = Args;
    R.Frame = Word();
    if (R.Frame != (Args == 0   ? 0x324u
                    : Args == 1 ? 0x31cu
                                : 0x320u) ||
        !Match({0x6a, 0x17, 0xff, 0x15}))
      return std::nullopt;
    const uint32_t Slot = Word();
    const Import *Imp = Image.findImportAt(Slot);
    if (!Imp || Imp->IATAddr != Slot ||
        Imp->Name != "IsProcessorFeaturePresent" ||
        !llvm::StringRef(Imp->Module).equals_insensitive("kernel32.dll") ||
        !Match({0x85, 0xc0, 0x74, 0x05}) ||
        !(Args ? Match({0x8b, 0x4d, 8}) : Match({0x6a, 2, 0x59})) ||
        !Match({0xcd, 0x29, 0xa3}))
      return std::nullopt;
    R.Eax = Word();
    // CONTEXT on i386. Verify every register and field relative to EAX.
    for (uint8_t Reg : {1, 2, 3, 6, 7}) {
      const unsigned Index = Reg < 4 ? Reg : Reg - 2;
      if (!Match({0x89, static_cast<uint8_t>(Reg * 8 + 5)}) ||
          Word() != R.Eax - Index * 4)
        return std::nullopt;
    }
    const auto Store = [&](llvm::ArrayRef<uint8_t> Bytes, uint32_t Address) {
      return Match(Bytes) && Word() == Address;
    };
    if (!Store({0x66, 0x8c, 0x15}, R.Eax + 24) ||
        !Store({0x66, 0x8c, 0x0d}, R.Eax + 12) ||
        !Store({0x66, 0x8c, 0x1d}, R.Eax - 24) ||
        !Store({0x66, 0x8c, 0x05}, R.Eax - 28) ||
        !Store({0x66, 0x8c, 0x25}, R.Eax - 32) ||
        !Store({0x66, 0x8c, 0x2d}, R.Eax - 36) ||
        !Store({0x9c, 0x8f, 0x05}, R.Eax + 16) ||
        !Store({0x8b, 0x45, 0, 0xa3}, R.Eax + 4) ||
        !Store({0x8b, 0x45, 4, 0xa3}, R.Eax + 8) ||
        !Store({0x8d, 0x45, 8, 0xa3}, R.Eax + 20) || !Match({0x8b, 0x85}) ||
        Word() != 0u - R.Frame)
      return std::nullopt;
    constexpr uint32_t ToEax = 0xb0;
    if (!Args && (!Store({0xc7, 5}, R.Eax - ToEax) || Word() != 0x10001))
      return std::nullopt;
    if (!Store({0xa1}, R.Eax + 8) || !Match({0xa3}))
      return std::nullopt;
    R.Record = Word() - 12;
    if (!Store({0xc7, 5}, R.Record) || Word() != 0xc0000409 ||
        !Store({0xc7, 5}, R.Record + 4) || Word() != 1)
      return std::nullopt;
    // The extended form clears a missing array, then decrements a count
    // above 14 once. Both compiler spellings have their own branch offsets.
    bool Short = false;
    if (Args == 3) {
      if (!Match({0x83, 0x7d, 0x0c, 0, 0x76}))
        return std::nullopt;
      Short = Match({10, 0x83, 0x7d, 16, 0, 0x75, 4, 0x83, 0x65, 12, 0});
      if ((!Short && !Match({13, 0x83, 0x7d, 16, 0, 0x75, 7, 0xc7, 0x45, 12, 0,
                             0, 0, 0})) ||
          !Store({0x83, 0x7d, 12, 14, 0x76, 7, 0x8b, 0x45, 12, 0x48, 0x89, 0x45,
                  12, 0x8b, 0x45, 12, 0x40, 0xa3},
                 R.Record + 16))
        return std::nullopt;
    } else if (!Store({0xc7, 5}, R.Record + 16) || Word() != 1)
      return std::nullopt;
    if (!Match({0x6a, 4, 0x58, 0x6b, 0xc0, 0}))
      return std::nullopt;
    if (Args) {
      if (!Store({0x8b, 0x4d, 8, 0x89, 0x88}, R.Record + 20))
        return std::nullopt;
    } else {
      if (!Store({0xc7, 0x80}, R.Record + 20) || Word() != 2 ||
          !Match({0x6a, 4, 0x58, 0x6b, 0xc0, 0, 0x8b, 0x0d}))
        return std::nullopt;
      R.Cookies[0] = Word();
      if (!Match(
              {0x89, 0x4c, 5, 0xf8, 0x6a, 4, 0x58, 0xc1, 0xe0, 0, 0x8b, 0x0d}))
        return std::nullopt;
      R.Cookies[1] = Word();
      if (!Match({0x89, 0x4c, 5, 0xf8}))
        return std::nullopt;
    }
    if (Args == 3 && (!(Short ? Match({0x83, 0x65, 0xfc, 0})
                              : Match({0xc7, 0x45, 0xfc, 0, 0, 0, 0})) ||
                      !Store({0xeb, 7,    0x8b, 0x45, 0xfc, 0x40, 0x89, 0x45,
                              0xfc, 0x8b, 0x45, 0xfc, 0x3b, 0x45, 12,   0x73,
                              0x15, 0x8b, 0x45, 0xfc, 0x8b, 0x4d, 0xfc, 0x8b,
                              0x55, 16,   0x8b, 0x0c, 0x8a, 0x89, 0x0c, 0x85},
                             R.Record + 24) ||
                      !Match({0xeb, 0xdc})))
      return std::nullopt;
    if (!Match({0x68}))
      return std::nullopt;
    R.Info = Word();
    if (!Match({0xe8}))
      return std::nullopt;
    const uint32_t Offset = Word();
    R.Submit = static_cast<uint32_t>(PC) + Offset;
    Match({0x90}); // Optional padding after the reporting call.
    if (!Match({0xc9, 0xc3}) || !Complete || PC > UINT32_MAX ||
        !Image.isCodeRange(Entry, PC - Entry) ||
        !Image.isCodeRange(R.Submit, 1))
      return std::nullopt;
    const auto Data = [&](uint32_t A, uint32_t Size, bool Write) {
      const Section *Sec = Image.getSectionFor(A);
      return A >= Image.Base && !(A % 4) && A <= UINT32_MAX - Size && Sec &&
             Sec == Image.getSectionFor(A + Size - 1) && !Sec->isExecutable() &&
             Sec->isReadable() && (!Write || Sec->isWritable());
    };
    if (R.Eax < ToEax || !Data(R.Eax - ToEax, ToEax + 28, true) ||
        !Data(R.Record, 80, true) || !Data(R.Info, 8, false) ||
        (R.Record < R.Eax + 28 && R.Record + 80 > R.Eax - ToEax) ||
        (!Args &&
         (!Data(R.Cookies[0], 4, false) || !Data(R.Cookies[1], 4, false))))
      return std::nullopt;
    R.End = PC;
    return R;
  }

  // The entry has to own EBP: allowing the C compiler to set up a frame
  // here would change both the caller's fields and the incoming registers.
  struct Bindings {
    std::string Eax;
    std::string Record;
    std::string Info;
    std::string Cookies[2];
  };

  std::string write(llvm::raw_ostream &OS, llvm::StringRef Name,
                    const Bindings &Storage, llvm::StringRef Callee,
                    bool Interior, llvm::StringRef Type,
                    llvm::ArrayRef<std::string> Parameters) const {
    std::string Decl = Type.str() + " " + Name.str() + "(";
    for (unsigned I = 0; I != Args; ++I) {
      if (I)
        Decl += ", ";
      Decl += Parameters[I] + " arg" + std::to_string(I);
    }
    Decl += Args ? ")" : "void)";
    const std::string Body = "neverd_context_" + Name.str();
    OS << "#if !defined(__i386__) || !defined(_WIN32)\n"
          "#error \"Win32 context capture requires x86 Windows\"\n#endif\n"
          "__attribute__((used,noinline,cdecl)) static uint32_t "
       << Body
       << "(const uint32_t *saved) {\n"
          "    typedef uint32_t word __attribute__((may_alias,aligned(1)));\n"
          "    volatile word *eax = (volatile word *)("
       << Storage.Eax
       << ");\n"
          "    volatile word *record = (volatile word *)("
       << Storage.Record
       << ");\n"
          "    volatile word *frame = (volatile word *)(uintptr_t)saved[2];\n"
          "    eax[0] = saved[7];\n    eax[-1] = saved[6];\n    eax[-2] = "
          "saved[5];\n"
          "    eax[-3] = saved[4];\n    eax[-4] = saved[1];\n    eax[-5] = "
          "saved[0];\n";
    const auto Segment = [&](llvm::StringRef Reg, int Offset) {
      OS << "    __asm__ volatile(\"movw %%" << Reg
         << ", %0\" : \"=m\"(*(volatile uint16_t *)(&eax[" << Offset
         << "])));\n";
    };
    Segment("ss", 6);
    Segment("cs", 3);
    Segment("ds", -6);
    Segment("es", -7);
    Segment("fs", -8);
    Segment("gs", -9);
    OS << "    eax[4] = saved[8];\n    eax[1] = frame[0];\n    eax[2] = "
          "frame[1];\n"
          "    eax[5] = (uint32_t)(uintptr_t)&frame[2];\n"
          "    __asm__ volatile(\"movl %0, %%eax\" : : \"m\"(frame[-"
       << Frame / 4 << "]) : \"eax\");\n";
    if (!Args)
      OS << "    eax[-44] = 0x10001U;\n";
    OS << "    record[3] = eax[2];\n    record[0] = 0xc0000409U;\n    "
          "record[1] = 1;\n";
    if (Args == 3)
      OS << "    if (frame[3] && !frame[4]) frame[3] = 0;\n"
            "    if (frame[3] > 14) --frame[3];\n"
            "    record[4] = frame[3] + 1;\n";
    else
      OS << "    record[4] = 1;\n";
    OS << "    record[5] = " << (Args ? "frame[2]" : "2") << ";\n";
    if (Args == 3)
      OS << "    for (frame[-1] = 0; frame[-1] < frame[3]; ++frame[-1])\n"
            "        record[6 + frame[-1]] = ((const word "
            "*)(uintptr_t)frame[4])[frame[-1]];\n";
    // Clang makes a volatile access atomic here, and calls a library for one
    // that is not aligned by its type where it knows the object: through a
    // pointer it does not.
    if (!Args)
      for (unsigned I = 0; I < 2; ++I)
        OS << "    " << (I ? "" : "const volatile word *")
           << "cookie = (const volatile word *)(" << Storage.Cookies[I]
           << ");\n    frame[-" << 2 - I << "] = cookie[0];\n";
    OS << "    return " << Callee << "((" << Type << ")(uintptr_t)("
       << Storage.Info
       << "));\n}\n"
          "__attribute__((naked)) "
       << Decl
       << " {\n"
          "    __asm__(\""
       << (Interior ? "" : "pushl %ebp\\n\\tmovl %esp, %ebp\\n\\t") << "subl $"
       << Frame
       << ", %esp\\n\\t\"\n"
          "            \"pushl $23\\n\\tcalll "
          "_IsProcessorFeaturePresent@4\\n\\ttestl %eax, %eax\\n\\tje "
          "1f\\n\\t\"\n"
          "            \""
       << (Args ? "movl 8(%ebp), %ecx" : "pushl $2\\n\\tpopl %ecx")
       << "\\n\\tint $0x29\\n1:\\n\\t\"\n"
          "            \"pushfl\\n\\tpushal\\n\\tpushl %esp\\n\\tcalll _"
       << Body << "\\n\\tleave\\n\\tretl\");\n}\n";
    return Decl;
  }
};
} // namespace neverd::c_stub
#endif
