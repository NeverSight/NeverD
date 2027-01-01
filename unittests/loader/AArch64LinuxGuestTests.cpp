//===- AArch64LinuxGuestTests.cpp - Unnamed nVHE code -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../lib/loader/AArch64LinuxGuest.h"
#include "gtest/gtest.h"

#include "llvm/Support/Endian.h"

#include <cstdint>
#include <initializer_list>
#include <utility>

namespace neverd {
namespace {

TEST(AArch64LinuxGuest, AnonymousPSCINeedsMatchingCallsAndCPUTables) {
  using ABI = AArch64LinuxRoutineABI;
  constexpr va_t Base = 0xffffffc000080000;
  constexpr unsigned Map = 0, Offset = 0x40, Host = 0x80, Handler = 0x100,
                     On = 0x180;
  constexpr uint32_t PAC = 0xd503233f, Push = 0xa9be7bfd, SMC = 0xd4000003,
                     Pass = 0xaa1303e1, SetCPU = 0x2a1603e0, Ret = 0xd65f03c0;
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::Raw;
  auto &Text = Image.addSegment("Image", Base, 0x200);
  Text.Data.resize(Text.Size);
  Text.FileSz = Text.Data.size();
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  const auto put = [&](unsigned At, std::initializer_list<uint32_t> Words) {
    for (uint32_t W : Words) {
      llvm::support::endian::write32le(Text.Data.data() + At, W);
      At += 4;
    }
  };
  const auto bl = [](unsigned From, unsigned To) {
    return 0x94000000 | (((To - From) >> 2) & 0x3ffffff);
  };
  for (unsigned At : {Map, Offset})
    put(At, {0xd503245f, 0x7100801f, 0x54000082, 0x90000008, 0xf8605900, Ret,
             0xd4210000}); // bti c; cmp w0,#32; b.hs; indexed LDR
  put(Host,
      {PAC, Push, 0xaa0003f3, 0xf9400000, SMC, Pass, bl(Host + 24, Handler),
       Pass, bl(Host + 32, On), SMC, SMC, SMC, 0xa9007e60, 0xa9017e7f, Ret});
  put(Handler, {PAC, Push, SMC, SMC, SMC, 0x52800060, 0x72b88000,
                bl(Handler + 28, On), 0x93407c00, Ret});
  put(On, {PAC, Push, 0xf9400433, SetCPU, bl(On + 16, Map), Ret, SetCPU,
           bl(On + 28, Offset), SetCPU, bl(On + 36, Offset), SMC, Ret});

  const auto read = [&](linux_arm64::PatchRanges Replacements = {},
                        const linux_arm64::PatchRanges &Sites = {}) {
    AArch64LinuxKernelMetadata Meta;
    Meta.ReplacementRanges = std::move(Replacements);
    linux_arm64::readUnnamedPSCIRelay(Image, Meta, Sites, Base,
                                      Base + Text.Size);
    return Meta.RoutineABIs;
  };
  // A replacement *between* bodies does not end the nVHE domain.
  const auto Roles = read({{Base + 0x60, Base + 0x70}});
  ASSERT_EQ(Roles.size(), 5u);
  EXPECT_EQ(Roles.at(Base + Host), ABI::KVMPSCIRelay);
  EXPECT_EQ(Roles.at(Base + Handler), ABI::KVMPSCIHandler);
  EXPECT_EQ(Roles.at(Base + On), ABI::KVMPSCICPUOn);
  EXPECT_EQ(Roles.at(Base + Map), ABI::LogicalCPUMap);
  EXPECT_EQ(Roles.at(Base + Offset), ABI::LogicalCPUMap);
  EXPECT_TRUE(Image.Symbols.empty());

  EXPECT_TRUE(read({{Base + On, Base + On + 4}}).empty());
  EXPECT_TRUE(read({}, {{Base + Handler + 24, Base + Handler + 28}}).empty());
  const auto reject = [&](unsigned At, uint32_t Wrong, uint32_t Original) {
    SCOPED_TRACE(At);
    put(At, {Wrong});
    EXPECT_TRUE(read().empty());
    put(At, {Original});
  };
  reject(Host + 16, 0xd4000002, SMC);  // HVC
  reject(Host + 28, 0xaa1403e1, Pass); // wrong context
  reject(Handler + 28, bl(Handler + 28, Map), bl(Handler + 28, On));
  reject(On + 36, bl(On + 36, Map), bl(On + 36, Offset));
  reject(Offset + 4, 0x7100401f, 0x7100801f); // different CPU counts
  reject(Map + 16, 0xf8615900, 0xf8605900);   // W1 instead of W0
  EXPECT_EQ(read(), Roles);
}

} // namespace
} // namespace neverd
