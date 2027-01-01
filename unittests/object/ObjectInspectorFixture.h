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
  const std::string Symbol =
      "?ProcessEvent@UObject@@UEAAXPEAVUFunction@@PEAX@Z";
  Bytes.replace(0x382, Symbol.size(), Symbol);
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
  nativePut(Bytes, 0x240 + 20, 1, 4);      // address table entries
  nativePut(Bytes, 0x240 + 24, 1, 4);      // names
  nativePut(Bytes, 0x240 + 28, 0x1080, 4); // address table
  nativePut(Bytes, 0x240 + 32, 0x1084, 4); // name pointers
  nativePut(Bytes, 0x240 + 36, 0x1088, 4); // ordinals
  Bytes.replace(0x2a0, 11, "UE5Mock.dll");
  nativePut(Bytes, 0x280, 0x1000, 4);
  nativePut(Bytes, 0x284, 0x1100, 4);
  nativePut(Bytes, 0x288, 0, 2);
  const std::string Symbol =
      "?ProcessEvent@UObject@@UEAAXPEAVUFunction@@PEAX@Z";
  Bytes.replace(0x300, Symbol.size(), Symbol);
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
