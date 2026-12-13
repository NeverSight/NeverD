//===- SignatureTreeTests.cpp - The directories of a signature tree -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/sigs/SignatureDB.h"

#include <filesystem>
#include <optional>

using namespace neverd;

namespace {

std::optional<std::filesystem::path> treeDirectory(BinaryFormat Format, Arch A,
                                                   Bitness Bits) {
  BinaryImage Img;
  Img.Format = Format;
  Img.Arch = A;
  Img.Bits = Bits;
  return sigs::SignatureDB::treeDirectory(Img);
}

TEST(SignatureTree, NamesTheDirectoryOfAnImagesFormatArchAndWidth) {
  EXPECT_EQ(treeDirectory(BinaryFormat::COFF, Arch::X64, Bitness::Bits64),
            std::filesystem::path("pe/x86/64"));
  EXPECT_EQ(treeDirectory(BinaryFormat::COFF, Arch::X86, Bitness::Bits32),
            std::filesystem::path("pe/x86/32"));
  EXPECT_EQ(treeDirectory(BinaryFormat::ELF, Arch::ARM, Bitness::Bits32),
            std::filesystem::path("elf/arm/32"));
  EXPECT_EQ(treeDirectory(BinaryFormat::MachO, Arch::AArch64, Bitness::Bits64),
            std::filesystem::path("macho/arm/64"));
}

TEST(SignatureTree, LinuxKernelPacksAreSeparateFromUserSpace) {
  BinaryImage Img;
  Img.Format = BinaryFormat::Raw;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  EXPECT_EQ(sigs::SignatureDB::treeDirectory(Img),
            std::filesystem::path("linux-kernel/arm/64"));
  Img.AArch64LinuxKernel.reset();
  Img.Format = BinaryFormat::ELF;
  Img.ELFMetadata.emplace();
  Img.Sections.push_back(Section{".BTF"});
  EXPECT_EQ(sigs::SignatureDB::treeDirectory(Img),
            std::filesystem::path("elf/arm/64"));
  for (const auto *Name : {".init.text", "__ex_table", "__ksymtab"})
    Img.Sections.push_back(Section{Name});
  EXPECT_EQ(sigs::SignatureDB::treeDirectory(Img),
            std::filesystem::path("linux-kernel/arm/64"));
  Img.Arch = Arch::X64;
  EXPECT_EQ(sigs::SignatureDB::treeDirectory(Img),
            std::filesystem::path("linux-kernel/x86/64"));
  Img.Arch = Arch::X86;
  Img.Bits = Bitness::Bits32;
  EXPECT_EQ(sigs::SignatureDB::treeDirectory(Img),
            std::filesystem::path("linux-kernel/x86/32"));
  Img.IsRelocatable = true;
  EXPECT_EQ(sigs::SignatureDB::treeDirectory(Img),
            std::filesystem::path("elf/x86/32"));
}

TEST(SignatureTree, HoldsNoDirectoryForOtherImages) {
  EXPECT_EQ(treeDirectory(BinaryFormat::ELF, Arch::EVM, Bitness::Bits64),
            std::nullopt);
  EXPECT_EQ(treeDirectory(BinaryFormat::Unknown, Arch::X64, Bitness::Bits64),
            std::nullopt);
}

} // namespace
