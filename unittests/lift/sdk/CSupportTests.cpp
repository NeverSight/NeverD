//===- CSupportTests.cpp - NeverD's C support library ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the copy of NeverD's C support library that libneverd embeds, through
/// the real C API: each file a unit's `neverd.support` note can name is there,
/// byte for byte the file it is built from, and no other name has a file; and
/// the note names, read back, the files it was printed with.
//===----------------------------------------------------------------------===//

#include "CExceptionSupport.h"
#include "SourceDefinitionNotes.h"
#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPICSupport.h"
#include "neverd/sdk/SupportNote.h"

#include "llvm/Support/MemoryBuffer.h"

#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

std::optional<std::string> take(const char *Text) {
  if (!Text)
    return std::nullopt;
  std::string Copy(Text);
  neverd_free_string(Text);
  return Copy;
}

/// Expects libneverd to serve \p Name byte for byte as the file it is built
/// from.
void expectServed(const std::string &Name) {
  SCOPED_TRACE(Name);
  const std::optional<std::string> Text =
      take(neverd_c_support_file(Name.c_str()));
  ASSERT_TRUE(Text.has_value());
  auto File = llvm::MemoryBuffer::getFile(std::string(NEVERD_C_SUPPORT_DIR) +
                                          "/" + Name);
  ASSERT_TRUE(static_cast<bool>(File)) << File.getError().message();
  EXPECT_EQ(*Text, (*File)->getBuffer().str());
}

TEST(CSupport, EveryFileAUnitNamesIsTheOneItIsBuiltFrom) {
  // The Itanium bridge's files for each of its targets, and the Microsoft
  // one's for x64, ARM64 and Thumb Windows.
  const std::pair<neverd::Arch, neverd::BinaryFormat> Targets[] = {
      {neverd::Arch::X64, neverd::BinaryFormat::ELF},
      {neverd::Arch::X86, neverd::BinaryFormat::ELF},
      {neverd::Arch::ARM, neverd::BinaryFormat::ELF},
      {neverd::Arch::AArch64, neverd::BinaryFormat::ELF},
      {neverd::Arch::AArch64, neverd::BinaryFormat::MachO},
      {neverd::Arch::X64, neverd::BinaryFormat::COFF}};
  for (const auto &[Target, Format] : Targets) {
    ASSERT_TRUE(neverd::hasCExceptionSupport(Target, Format));
    for (const std::string &Name :
         neverd::itaniumCExceptionSupportFiles(Target, Format))
      expectServed(Name);
  }
  for (const neverd::Arch Target :
       {neverd::Arch::X64, neverd::Arch::AArch64, neverd::Arch::ARM}) {
    EXPECT_TRUE(
        neverd::hasMsvcCExceptionSupport(Target, neverd::BinaryFormat::COFF));
    EXPECT_FALSE(
        neverd::hasMsvcCExceptionSupport(Target, neverd::BinaryFormat::ELF));
    for (const std::string &Name : neverd::msvcCExceptionSupportFiles(Target))
      expectServed(Name);
  }
  // The Go routines, whatever the target.
  for (const std::string &Name : neverd::goExceptionSupportFiles())
    expectServed(Name);
  // AArch64's result storage in X8.
  for (const std::string &Name : neverd::aarch64ABISupportFiles())
    expectServed(Name);
}

TEST(CSupport, ThumbWindowsNamesItsOwnCxxTrampoline) {
  EXPECT_FALSE(neverd::hasMsvcCExceptionSupport(neverd::Arch::X86,
                                                neverd::BinaryFormat::COFF));
  const auto Files = neverd::msvcCExceptionSupportFiles(neverd::Arch::ARM);
  EXPECT_EQ(Files,
            (std::set<std::string>{"neverd_eh_msvc.c", "neverd_eh_msvc.h",
                                   "neverd_eh_msvc_arm.S"}));
  const auto Note = neverd::sdk::supportNote(Files);
  EXPECT_NE(Note.find("clang for Thumb Windows"), std::string::npos) << Note;
  EXPECT_EQ(Note.find("neverd_eh_msvc_x86_64.S"), std::string::npos) << Note;
}

TEST(CSupport, NoOtherNameHasAFile) {
  for (const char *Name : {"", "neverd_eh", "NEVERD_EH.H", "./neverd_eh.h",
                           "../c-support/neverd_eh.h", "neverd_eh.h "}) {
    SCOPED_TRACE(Name);
    EXPECT_FALSE(take(neverd_c_support_file(Name)).has_value());
  }
  EXPECT_FALSE(take(neverd_c_support_file(nullptr)).has_value());
}

TEST(CSupport, TheNoteReadsBackTheFilesItWasPrintedWith) {
  // The SDK prints the note at a unit's head; the CLI's --support-dir and the
  // workbench's source export read it back to write the files beside the C.
  const std::set<std::string> Units[] = {
      {"neverd_go.c", "neverd_go.h"},
      {"neverd_eh.h", "neverd_eh_itanium.cpp", "neverd_eh_x86_64.S"},
      {"neverd_eh.h", "neverd_eh_i386.S", "neverd_eh_itanium.cpp"},
      {"neverd_eh.h", "neverd_eh_arm.S", "neverd_eh_itanium.cpp"},
      {"neverd_eh.h", "neverd_eh_itanium.cpp", "neverd_eh_mingw_x86_64.S"},
      {"neverd_eh_msvc.c", "neverd_eh_msvc.h", "neverd_eh_msvc_aarch64.S"},
      {"neverd_eh_msvc.c", "neverd_eh_msvc.h", "neverd_eh_msvc_arm.S"},
      {"neverd_eh_msvc.c", "neverd_eh_msvc.h", "neverd_eh_msvc_x86_64.S"},
      {"neverd_abi.h", "neverd_abi_aarch64.S"},
      {"neverd_abi.h", "neverd_abi_aarch64.S", "neverd_go.c", "neverd_go.h"}};
  for (const std::set<std::string> &Files : Units) {
    const std::string Note = neverd::sdk::supportNote(Files);
    const std::vector<std::string> Named =
        neverd::sdk::supportNoteFiles(Note + "int f(void);\n");
    EXPECT_EQ(Named, std::vector<std::string>(Files.begin(), Files.end()));
    // The AArch64 routine is assembled with the C, which calls it where it
    // is built for AArch64.
    EXPECT_EQ(Note.find("assemble neverd_abi_aarch64.S") != std::string::npos,
              Files.count("neverd_abi_aarch64.S") != 0)
        << Note;
  }
  EXPECT_TRUE(neverd::sdk::supportNoteFiles("int f(void);\n").empty());
  EXPECT_TRUE(
      neverd::sdk::supportNoteFiles(neverd::sdk::supportNote({})).empty());
  // A note with no explanation ends at the comment's end.
  EXPECT_EQ(neverd::sdk::supportNoteFiles("/* neverd.support: a.h b.c */\n"),
            (std::vector<std::string>{"a.h", "b.c"}));
}

} // namespace
