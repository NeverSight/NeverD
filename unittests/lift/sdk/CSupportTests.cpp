//===- CSupportTests.cpp - NeverD's C support library ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the copy of NeverD's C support library that libneverd embeds, through
/// the real C API: each file a unit's `neverd.support` note can name is there,
/// byte for byte the file it is built from, and no other name has a file.
//===----------------------------------------------------------------------===//

#include "CExceptionSupport.h"
#include "gtest/gtest.h"

#include "neverd/sdk/NeverDCAPICSupport.h"

#include "llvm/Support/MemoryBuffer.h"

#include <optional>
#include <string>
#include <utility>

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
  // The Itanium bridge's files for each of its ISAs, and the Microsoft
  // one's for x64 Windows.
  const std::pair<neverd::Arch, neverd::BinaryFormat> Targets[] = {
      {neverd::Arch::X64, neverd::BinaryFormat::ELF},
      {neverd::Arch::AArch64, neverd::BinaryFormat::ELF},
      {neverd::Arch::X64, neverd::BinaryFormat::COFF}};
  for (const auto &[Target, Format] : Targets)
    for (const std::string &Name :
         neverd::cExceptionSupportFiles(Target, Format))
      expectServed(Name);
  // The Go routines, whatever the target.
  for (const std::string &Name : neverd::goExceptionSupportFiles())
    expectServed(Name);
}

TEST(CSupport, NoOtherNameHasAFile) {
  for (const char *Name : {"", "neverd_eh", "NEVERD_EH.H", "./neverd_eh.h",
                           "../c-support/neverd_eh.h", "neverd_eh.h "}) {
    SCOPED_TRACE(Name);
    EXPECT_FALSE(take(neverd_c_support_file(Name)).has_value());
  }
  EXPECT_FALSE(take(neverd_c_support_file(nullptr)).has_value());
}

} // namespace
