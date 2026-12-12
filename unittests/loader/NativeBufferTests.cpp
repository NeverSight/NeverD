#include "../web/NativeFixture.h"
#include "gtest/gtest.h"

#include "neverd/support/BinaryLoading.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

namespace neverd {
namespace {

TEST(NativeBuffer, FileLoaderChoicesNeverOverrideCapturedNativeBytes) {
  const auto Bytes = web::test::nativeELF();
  const llvm::MemoryBufferRef Buffer(Bytes, "/nonexistent/captured-input.exe");
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO,
        BinaryFormat::Raw, BinaryFormat::EVM}) {
    BinaryLoadOptions Options;
    Options.Choice.Format = Format;
    auto Image = loadBinaryBuffer(Buffer, Options);
    ASSERT_FALSE(bool(Image));
    EXPECT_EQ(llvm::toString(Image.takeError()),
              "native buffer does not accept a loader choice");
  }
  auto Image = loadBinaryBuffer(Buffer);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Format, BinaryFormat::ELF);
  EXPECT_EQ(Image->Entry, 0x400100U);
  EXPECT_EQ(Image->Raw.size(), Bytes.size());
}

TEST(NativeBuffer, Arm64BootBranchIsNotAMachineZeroCoffObject) {
  // The two low bytes of B are zero. The visible boot mapping, not the
  // physical text offset, starts at the branch.
  std::string Bytes(0x41000, '\0');
  llvm::support::endian::write32le(Bytes.data(), 0x14010000);
  llvm::support::endian::write64le(Bytes.data() + 8, 0x80000);
  llvm::support::endian::write64le(Bytes.data() + 16, 0x42000);
  llvm::support::endian::write32le(Bytes.data() + 56, 0x644d5241);
  llvm::support::endian::write32le(Bytes.data() + 0x40000, 0xd65f03c0);
  const llvm::MemoryBufferRef Buffer(Bytes, "captured.Image");
  auto Image = loadBinaryBuffer(Buffer);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Format, BinaryFormat::Raw);
  EXPECT_EQ(Image->Arch, Arch::AArch64);
  EXPECT_EQ(Image->abiFormat(), BinaryFormat::ELF);
  EXPECT_EQ(Image->Entry, 0u);
  EXPECT_EQ(Image->Base, 0u);
  // A header alone does not describe sections.
  ASSERT_EQ(Image->Segments.size(), 1u);
  EXPECT_EQ(Image->Segments.front().Name, "seg000");
  EXPECT_EQ(Image->Raw.size(), Bytes.size());
  Bytes[0x40000] = 0;
  const auto *Code = Image->readVA(0x40000, 4);
  ASSERT_NE(Code, nullptr);
  EXPECT_EQ(llvm::support::endian::read32le(Code), 0xd65f03c0u);
}

} // namespace
} // namespace neverd
