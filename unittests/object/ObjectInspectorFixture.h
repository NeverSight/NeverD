//===- ObjectInspectorFixture.h - Benign artifact fixtures --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Small files with different physical and loader address spaces.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_OBJECT_OBJECTINSPECTORFIXTURE_H
#define NEVERD_UNITTESTS_OBJECT_OBJECTINSPECTORFIXTURE_H

#include "../web/NativeFixture.h"

#include <algorithm>

namespace neverd::object::test {

using web::test::nativePut;

inline std::string certificatePE() {
  auto Bytes = web::test::nativePE();
  const auto Tail = Bytes.size();
  Bytes.resize(Tail + 16);
  nativePut(Bytes, Tail, 16, 4);
  nativePut(Bytes, Tail + 4, 0x200, 2);
  nativePut(Bytes, Tail + 6, 2, 2);
  Bytes.replace(Tail + 8, 8, "CERTDATA");
  constexpr unsigned Directories = 0x98 + 112;
  nativePut(Bytes, Directories + 4 * 8, Tail, 4);
  nativePut(Bytes, Directories + 4 * 8 + 4, 16, 4);
  // An ordinary RVA-valued entry with mapped bytes distinct from CERTDATA.
  nativePut(Bytes, Directories + 7 * 8, 0x1002, 4);
  nativePut(Bytes, Directories + 7 * 8 + 4, 2, 4);
  return Bytes;
}

inline std::string unrealImportPE() {
  auto Bytes = web::test::nativePE();
  constexpr unsigned Directories = 0x98 + 112;
  nativePut(Bytes, Directories + 8, 0x1040, 4);
  nativePut(Bytes, Directories + 12, 40, 4);
  nativePut(Bytes, 0x190, 1024, 4); // .text virtual size
  nativePut(Bytes, 0x240, 0x1100, 4); // import lookup table
  nativePut(Bytes, 0x24c, 0x10a0, 4); // module name
  nativePut(Bytes, 0x250, 0x1100, 4); // import address table
  Bytes.replace(0x2a0, 11, "UE5Mock.dll");
  nativePut(Bytes, 0x300, 0x1180, 8);
  nativePut(Bytes, 0x308, 0x11c0, 8);
  const std::string Symbol =
      "?ProcessEvent@UObject@@UEAAXPEAVUFunction@@PEAX@Z";
  Bytes.replace(0x382, Symbol.size(), Symbol);
  const std::string Global = "?GEngine@@3PEAVUEngine@@EA";
  Bytes.replace(0x3c2, Global.size(), Global);
  return Bytes;
}

inline std::string unrealExportPE() {
  auto Bytes = web::test::nativePE();
  constexpr unsigned Directories = 0x98 + 112;
  nativePut(Bytes, Directories, 0x1040, 4);
  nativePut(Bytes, Directories + 4, 0x100, 4);
  nativePut(Bytes, 0x190, 1024, 4); // .text virtual size
  nativePut(Bytes, 0x240 + 12, 0x10a0, 4); // module name
  nativePut(Bytes, 0x240 + 16, 1, 4);      // ordinal base
  nativePut(Bytes, 0x240 + 20, 2, 4);      // address table entries
  nativePut(Bytes, 0x240 + 24, 2, 4);      // names
  nativePut(Bytes, 0x240 + 28, 0x1080, 4); // address table
  nativePut(Bytes, 0x240 + 32, 0x1088, 4); // name pointers
  nativePut(Bytes, 0x240 + 36, 0x1090, 4); // ordinals
  Bytes.replace(0x2a0, 11, "UE5Mock.dll");
  nativePut(Bytes, 0x280, 0x1000, 4);
  nativePut(Bytes, 0x284, 0x1001, 4);
  // Export name pointer table must be sorted lexicographically ("?GEngine..." < "?ProcessEvent...").
  nativePut(Bytes, 0x288, 0x1140, 4);
  nativePut(Bytes, 0x28c, 0x1100, 4);
  nativePut(Bytes, 0x290, 1, 2);
  nativePut(Bytes, 0x292, 0, 2);
  const std::string Symbol =
      "?ProcessEvent@UObject@@UEAAXPEAVUFunction@@PEAX@Z";
  Bytes.replace(0x300, Symbol.size(), Symbol);
  const std::string Global = "?GEngine@@3PEAVUEngine@@EA";
  Bytes.replace(0x340, Global.size(), Global);
  return Bytes;
}

inline std::string unrealELF() {
  std::string Bytes(1024, '\0');
  Bytes.replace(0, 7, "\177ELF\2\1\1", 7);
  nativePut(Bytes, 16, 1, 2);  // ET_REL
  nativePut(Bytes, 18, 62, 2); // x86-64
  nativePut(Bytes, 20, 1, 4);
  nativePut(Bytes, 40, 0x200, 8);
  nativePut(Bytes, 52, 64, 2);
  nativePut(Bytes, 58, 64, 2);
  nativePut(Bytes, 60, 5, 2);
  nativePut(Bytes, 62, 4, 2);
  Bytes[0x100] = '\xc3';

  const std::string Symbol =
      "_ZNK17APlayerController28ProjectWorldLocationToScreenEN2UE4Math7TVectorIdEE"
      "RNS1_8TVector2IdEEb";
  const std::string Global = "GEngine";
  const std::string Strings =
      std::string("\0", 1) + Symbol + '\0' + Global + '\0';
  Bytes.replace(0x340, Strings.size(), Strings);
  nativePut(Bytes, 0x120, 1, 4);
  Bytes[0x124] = '\x12'; // global function
  nativePut(Bytes, 0x126, 1, 2);
  nativePut(Bytes, 0x130, 1, 8);
  nativePut(Bytes, 0x138, 1 + uint32_t(Symbol.size()) + 1, 4);
  Bytes[0x13c] = '\x11'; // global object
  nativePut(Bytes, 0x13e, 1, 2);

  const std::string Names("\0.text\0.symtab\0.strtab\0.shstrtab\0", 33);
  Bytes.replace(0x3c0, Names.size(), Names);
  const auto Section = [&](uint64_t At, uint32_t Name, uint32_t Type,
                           uint64_t Flags, uint64_t Offset, uint64_t Size,
                           uint32_t Link = 0, uint32_t Info = 0,
                           uint64_t Alignment = 1, uint64_t EntrySize = 0) {
    nativePut(Bytes, At, Name, 4);
    nativePut(Bytes, At + 4, Type, 4);
    nativePut(Bytes, At + 8, Flags, 8);
    nativePut(Bytes, At + 24, Offset, 8);
    nativePut(Bytes, At + 32, Size, 8);
    nativePut(Bytes, At + 40, Link, 4);
    nativePut(Bytes, At + 44, Info, 4);
    nativePut(Bytes, At + 48, Alignment, 8);
    nativePut(Bytes, At + 56, EntrySize, 8);
  };
  Section(0x240, 1, 1, 0x6, 0x100, 1);
  Section(0x280, 7, 2, 0, 0x108, 72, 3, 1, 8, 24);
  Section(0x2c0, 15, 3, 0, 0x340, Strings.size());
  Section(0x300, 23, 3, 0, 0x3c0, Names.size());
  return Bytes;
}

inline std::string unrealMachO() {
  std::string Bytes(1024, '\0');
  nativePut(Bytes, 0, 0xfeedfacf, 4);
  nativePut(Bytes, 4, 0x01000007, 4);
  nativePut(Bytes, 8, 3, 4);
  nativePut(Bytes, 12, 1, 4); // MH_OBJECT
  nativePut(Bytes, 16, 2, 4);
  nativePut(Bytes, 20, 176, 4);

  nativePut(Bytes, 32, 0x19, 4); // LC_SEGMENT_64
  nativePut(Bytes, 36, 152, 4);
  Bytes.replace(40, 6, "__TEXT");
  nativePut(Bytes, 72, 0x300, 8);
  nativePut(Bytes, 80, 1, 8);
  nativePut(Bytes, 96, 1, 4);
  Bytes.replace(104, 6, "__text");
  Bytes.replace(120, 6, "__TEXT");
  nativePut(Bytes, 144, 1, 8);
  nativePut(Bytes, 152, 0x300, 4);
  nativePut(Bytes, 168, 0x80000400, 4);

  const std::string Symbol =
      "__ZNK17APlayerController28ProjectWorldLocationToScreenEN2UE4Math7TVectorIdEE"
      "RNS1_8TVector2IdEEb";
  const std::string Global = "_GEngine";
  const std::string Strings =
      std::string("\0", 1) + Symbol + '\0' + Global + '\0';
  nativePut(Bytes, 184, 2, 4); // LC_SYMTAB
  nativePut(Bytes, 188, 24, 4);
  nativePut(Bytes, 192, 208, 4);
  nativePut(Bytes, 196, 2, 4);
  nativePut(Bytes, 200, 240, 4);
  nativePut(Bytes, 204, Strings.size(), 4);
  nativePut(Bytes, 208, 1, 4);
  Bytes[212] = '\x0f'; // external, defined in a section
  Bytes[213] = 1;
  nativePut(Bytes, 224, 1 + uint32_t(Symbol.size()) + 1, 4);
  Bytes[228] = '\x0f'; // external, defined in a section
  Bytes[229] = 1;
  Bytes.replace(240, Strings.size(), Strings);
  Bytes[0x300] = '\xc3';
  return Bytes;
}

inline std::string elfUserNote() {
  std::string Bytes(0x200, '\0');
  Bytes.replace(0, 7, "\177ELF\2\1\1", 7);
  nativePut(Bytes, 16, 1, 2); // ET_REL
  nativePut(Bytes, 18, 62, 2);
  nativePut(Bytes, 20, 1, 4);
  nativePut(Bytes, 40, 0x100, 8);
  nativePut(Bytes, 52, 64, 2);
  nativePut(Bytes, 58, 64, 2);
  nativePut(Bytes, 60, 3, 2);
  nativePut(Bytes, 62, 1, 2);
  const std::string Names("\0.shstrtab\0.note.neverd\0", 24);
  Bytes.replace(0x60, Names.size(), Names);
  nativePut(Bytes, 0x140, 1, 4);
  nativePut(Bytes, 0x144, 3, 4); // SHT_STRTAB
  nativePut(Bytes, 0x158, 0x60, 8);
  nativePut(Bytes, 0x160, Names.size(), 8);
  nativePut(Bytes, 0x170, 1, 8);
  nativePut(Bytes, 0x180, 11, 4);
  nativePut(Bytes, 0x184, 7, 4); // SHT_NOTE
  nativePut(Bytes, 0x198, 0x80, 8);
  nativePut(Bytes, 0x1a0, 28, 8);
  nativePut(Bytes, 0x1b0, 4, 8);
  nativePut(Bytes, 0x80, 7, 4);
  nativePut(Bytes, 0x84, 8, 4);
  nativePut(Bytes, 0x88, 1, 4);
  Bytes.replace(0x8c, 6, "NeverD");
  Bytes.replace(0x94, 8, "Original");
  Bytes.append("TRAILER");
  return Bytes;
}

inline std::string elfWithoutSections() {
  auto Bytes = web::test::nativeELF();
  nativePut(Bytes, 104, Bytes.size() + 64, 8);
  return Bytes;
}

inline std::string peUserMetadata() {
  auto Bytes = web::test::nativePE();
  nativePut(Bytes, 0x98 + 64, 1, 4);
  Bytes.append("NeverD\1\0Original", 16);
  return Bytes;
}

inline std::string coffUserMetadata() {
  std::string Bytes(60, '\0');
  nativePut(Bytes, 0, 0x8664, 2);
  nativePut(Bytes, 2, 1, 2);
  Bytes.replace(20, 7, ".ndmeta");
  nativePut(Bytes, 36, 16, 4);
  nativePut(Bytes, 40, 60, 4);
  nativePut(Bytes, 56, 0x840, 4);
  Bytes.append("NeverD\1\0Original", 16);
  return Bytes;
}

inline std::string machoUserNote() {
  auto Bytes = web::test::nativeMachO();
  nativePut(Bytes, 16, 3, 4);
  nativePut(Bytes, 20, 216, 4);
  nativePut(Bytes, 208, 0x31, 4); // LC_NOTE
  nativePut(Bytes, 212, 40, 4);
  Bytes.replace(216, 6, "NeverD");
  nativePut(Bytes, 232, Bytes.size(), 8);
  nativePut(Bytes, 240, 8, 8);
  Bytes.append("Original");
  return Bytes;
}

inline std::string universalMachO(bool Notes = false) {
  constexpr unsigned First = 0x1000, Second = 0x2000;
  auto X64 = Notes ? machoUserNote() : web::test::nativeMachO();
  auto ARM64 = Notes ? machoUserNote() : web::test::nativeMachO();
  nativePut(ARM64, 4, 0x0100000c, 4);
  nativePut(ARM64, 8, 0, 4);
  ARM64.replace(256, 6, "\x40\x05\x80\x52\xc0\x03", 6);
  std::string Bytes(Second + ARM64.size(), '\0');
  auto big32 = [&](unsigned At, uint32_t V) {
    nativePut(Bytes, At, V, 4);
    std::reverse(Bytes.begin() + At, Bytes.begin() + At + 4);
  };
  big32(0, 0xcafebabe);
  big32(4, 2);
  big32(8, 0x01000007);
  big32(12, 3);
  big32(16, First);
  big32(20, X64.size());
  big32(24, 12);
  big32(28, 0x0100000c);
  big32(32, 0);
  big32(36, Second);
  big32(40, ARM64.size());
  big32(44, 12);
  Bytes.replace(First, X64.size(), X64);
  Bytes.replace(Second, ARM64.size(), ARM64);
  return Bytes;
}

} // namespace neverd::object::test

#endif // NEVERD_UNITTESTS_OBJECT_OBJECTINSPECTORFIXTURE_H
