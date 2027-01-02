//===- LinuxFileNamespaceTests.cpp - Independent raw FD contracts -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Both LP64 ABIs share exact dirent64 bytes, user-copy and open descriptions.
#include "LinuxFileTestMetadata.h"
#include "gtest/gtest.h"
#include "os/linux/kernel/LinuxServices.h"

#include "neverd/emulation/ExecutionConfiguration.h"

#include "llvm/Support/Endian.h"

#include <initializer_list>
#include <set>
#include <utility>

namespace neverd::emulation {
namespace {
using linux_model::ServiceKind;
constexpr uint64_t Base = 0x20000000;
class LinuxFileNamespace : public testing::TestWithParam<GuestArchitecture> {
protected:
  std::optional<BackendSelection> Backend;
  ProcessOptions Options;
  ProcessResult Report{ProcessProfile::LinuxELF64,
                       GuestArchitecture::X64,
                       ExecutionBackendKind::Unicorn,
                       {}};
  linux_model::MemoryLayout Layout{0x800000000000ULL, 4096};
  std::unique_ptr<linux_model::LinuxServices> Kernel;
  ExecutionBackend &cpu() { return *Backend->CPU; }
  void SetUp() override {
    ExecutionConfiguration C;
    C.Backend = ExecutionBackendKind::Unicorn;
    C.Architecture = GetParam();
    C.Contract = GetParam() == GuestArchitecture::X64
                     ? ExecutionContract::CheckedUserX64
                     : ExecutionContract::CheckedUserAArch64;
    auto P = probeExecutionBackend(C);
    ASSERT_TRUE(bool(P)) << llvm::toString(P.takeError());
    if (P->Availability != BackendAvailability::Available)
      GTEST_SKIP() << P->Reason;
    Backend.emplace(llvm::cantFail(createExecutionBackend(C, 4 * 1024 * 1024)));
    llvm::cantFail(
        cpu().addressSpace()->map(Base, 8192, Read | Write | UserAccessible));
    Options.LinuxFiles.emplace();
    Options.LinuxFiles->Files["/files/data"] = {'a', 'b', 'c'};
    Options.LinuxFiles->WriteLimits["/files/data"] = 8192;
    LinuxFileMetadata M;
    M.Mode = 0100644;
    M.Inode = 42;
    M.BlockSize = 4096;
    M.Size = 3;
    Options.LinuxFiles->Metadata["/files/data"] = M;
    Options.LinuxFiles->DynamicProcFDs = true;
    Options.LinuxFiles->Directories = {"/empty"};
    Kernel = std::make_unique<linux_model::LinuxServices>(
        cpu(), Layout, Base + 8192, Options, Report);
  }
  std::optional<uint64_t> call(ServiceKind K, uint64_t A = 0, uint64_t B = 0,
                               uint64_t C = 0, uint64_t D = 0, uint64_t E = 0,
                               uint64_t F = 0) {
    return llvm::cantFail(Kernel->handle(K, {0, 0, {A, B, C, D, E, F}, {}}));
  }
  std::optional<uint64_t> openResult(const char *Name, unsigned Flags = 0) {
    path(Name);
    return call(ServiceKind::OpenAt, uint64_t(-100), Base, Flags);
  }
  uint64_t open(const char *Name, unsigned Flags = 0) {
    return *openResult(Name, Flags);
  }
  void path(const char *Name) {
    llvm::StringRef S(Name);
    std::vector<uint8_t> V(S.begin(), S.end());
    V.push_back(0);
    llvm::cantFail(cpu().write(Base, V));
  }
  std::vector<uint8_t> bytes(uint64_t At, unsigned Count) {
    std::vector<uint8_t> V(Count);
    llvm::cantFail(cpu().read(At, V));
    return V;
  }
  void vectors(std::initializer_list<std::pair<uint64_t, uint64_t>> Entries,
               uint64_t At = Base + 256) {
    for (auto [Address, Size] : Entries) {
      llvm::cantFail(cpu().writeInteger(At, Address, 8));
      llvm::cantFail(cpu().writeInteger(At + 8, Size, 8));
      At += 16;
    }
  }
  void trackWrites() {
    Options.LinuxFiles->TrackWriteMetadata.insert("/files/data");
    auto &M = Options.LinuxFiles->Metadata.at("/files/data");
    M.Blocks = 8;
    M.LinkCount = 1;
    M.AccessTime = {3, 4};
    M.ModificationTime = {5, 6};
    M.ChangeTime = {7, 8};
    Options.LinuxTime.emplace().Clocks[0] = {100, 123};
    llvm::cantFail(linux_model::validateFileOptions(*Options.LinuxFiles));
  }
  std::vector<uint8_t> stat(uint64_t FD) {
    EXPECT_EQ(call(ServiceKind::Fstat, FD, Base + 1024), 0u);
    return bytes(Base + 1024, GetParam() == GuestArchitecture::X64 ? 144 : 128);
  }
};

LinuxFileMetadata directorySnapshot() {
  LinuxFileMetadata M;
  M.Device = 7;
  M.Inode = 91;
  M.Mode = 0042775;
  M.UID = 1000;
  M.GID = 1234;
  M.LinkCount = 2;
  M.Size = 40;
  M.BlockSize = 4096;
  M.AccessTime = {3, 4};
  M.ModificationTime = {5, 6};
  M.ChangeTime = {7, 8};
  return M;
}

void enableFileRename(ProcessOptions &Options) {
  auto &F = *Options.LinuxFiles;
  auto &M = F.Metadata.at("/files/data");
  M.Device = 7;
  M.UID = M.GID = 1000;
  M.LinkCount = 1;
  M.Blocks = 8;
  M.AccessTime = {3, 4};
  M.ModificationTime = {5, 6};
  M.ChangeTime = {7, 8};
  F.TrackWriteMetadata.insert("/files/data");
  auto Parent = directorySnapshot();
  Parent.Size = 60;
  F.DirectoryCreation.emplace().Parents["/files"] = Parent;
  F.Directories.push_back("/files");
  F.FileRenames.emplace().Parents.insert("/files");
  F.FileRenames->Limit = 2;
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
}

TEST_P(LinuxFileNamespace, UtimensHonorsDescriptorAndPathErrorOrder) {
  constexpr uint64_t Now = (1u << 30) - 1, Omit = Now - 1;
  constexpr uint64_t Times = Base + 256;
  auto Set = [&](uint64_t FD, uint64_t Name, uint64_t Flags = 0) {
    return call(ServiceKind::UtimensAt, FD, Name, Times, Flags);
  };
  auto FD = open("/files/data");
  vectors({{0, Omit}, {1, Omit}});
  EXPECT_EQ(Set(99, 1, ~0ULL), 0u);
  EXPECT_EQ(call(ServiceKind::UtimensAt, 99, 1, Base + 8192 - 31, 1),
            uint64_t(-14));
  vectors({{0, Now}, {1, Now}});
  EXPECT_EQ(Set(FD, 0), std::nullopt);
  enableFileRename(Options);
  auto Before = stat(FD);
  Options.LinuxTime.reset();
  EXPECT_EQ(Set(FD, 0), std::nullopt);
  EXPECT_EQ(stat(FD), Before);
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  vectors({{0, Now}, {1, 1000000000}});
  EXPECT_EQ(Set(FD, 0), uint64_t(-22));
  EXPECT_EQ(Set(99, 0), uint64_t(-9));
  EXPECT_EQ(Set(99, 0, 0x1000), uint64_t(-22));
  path("/files/missing");
  EXPECT_EQ(Set(-100, Base), uint64_t(-2));
  EXPECT_EQ(stat(FD), Before);
  vectors({{0, UINT64_MAX}, {1, 0}});
  EXPECT_EQ(Set(FD, 0), uint64_t(-22));
  vectors({{uint64_t(-7), 999999999}, {0, Omit}});
  EXPECT_EQ(Set(FD, 0), 0u);
  llvm::support::endian::write64le(Before.data() + 72, uint64_t(-7));
  llvm::support::endian::write64le(Before.data() + 80, 999999999);
  llvm::support::endian::write64le(Before.data() + 104, 100);
  llvm::support::endian::write64le(Before.data() + 112, 123);
  EXPECT_EQ(stat(FD), Before);
  EXPECT_EQ(Options.LinuxFiles->Metadata.at("/files/data").AccessTime.Seconds,
            3);
  vectors({{uint64_t(INT64_MIN), 7}, {uint64_t(INT64_MAX), 999999999}});
  EXPECT_EQ(Set(FD, 0), 0u);
  llvm::support::endian::write64le(Before.data() + 72, uint64_t(INT64_MIN));
  llvm::support::endian::write64le(Before.data() + 80, 0);
  llvm::support::endian::write64le(Before.data() + 88, uint64_t(INT64_MAX));
  llvm::support::endian::write64le(Before.data() + 96, 0);
  EXPECT_EQ(stat(FD), Before);
}

TEST_P(LinuxFileNamespace,
       UtimensTouchUsesWritePermissionAndDirectoryIdentity) {
  constexpr uint64_t Now = (1u << 30) - 1, Omit = Now - 1;
  constexpr uint64_t Times = Base + 256;
  enableFileRename(Options);
  auto &F = *Options.LinuxFiles;
  F.WorkingDirectory = "/files";
  auto &M = F.Metadata.at("/files/data");
  M.UID = 1001;
  M.Mode = 0100444;
  auto FD = open("/files/data");
  auto Dir = open("/files");
  auto Before = stat(FD);
  EXPECT_EQ(call(ServiceKind::UtimensAt, FD, 0, 0, 0), uint64_t(-13));
  vectors({{0, Now}, {0, Omit}});
  EXPECT_EQ(call(ServiceKind::UtimensAt, FD, 0, Times, 0), uint64_t(-1));
  EXPECT_EQ(stat(FD), Before);
  M.Mode = 0100666;
  EXPECT_EQ(call(ServiceKind::UtimensAt, FD, 0, Times, 0), uint64_t(-1));
  vectors({{0, Now}, {0, Now}});
  EXPECT_EQ(call(ServiceKind::UtimensAt, FD, 0, Times, 0), 0u);
  auto Updated = stat(FD);
  for (unsigned Offset : {72u, 88u, 104u}) {
    EXPECT_EQ(llvm::support::endian::read64le(Updated.data() + Offset), 100u);
    EXPECT_EQ(llvm::support::endian::read64le(Updated.data() + Offset + 8),
              123u);
  }
  path("");
  vectors({{123, Omit}, {UINT64_C(0x123456789), 789}});
  EXPECT_EQ(call(ServiceKind::UtimensAt, -100, Base, Times, 0x1000), 0u);
  auto Status = stat(Dir);
  EXPECT_EQ(llvm::support::endian::read64le(Status.data() + 72), 3u);
  EXPECT_EQ(llvm::support::endian::read64le(Status.data() + 88),
            UINT64_C(0x123456789));
  EXPECT_EQ(llvm::support::endian::read64le(Status.data() + 96), 789u);
  EXPECT_EQ(llvm::support::endian::read64le(Status.data() + 104), 100u);
}

TEST_P(LinuxFileNamespace, TrackedAccessUsesFirstMatchingPermissionClass) {
  enableFileRename(Options);
  auto &F = *Options.LinuxFiles;
  F.WorkingDirectory = "/files";
  F.DynamicProc = LinuxProcOptions{"fixture", 12};
  F.DynamicProc->Groups = std::vector<uint32_t>{7, 70001};
  auto &M = F.Metadata.at("/files/data");
  M.Mode = 0100421;
  auto Check = [&](unsigned Bits) {
    path("data");
    for (unsigned Mask = 0; Mask < 8; ++Mask) {
      const auto Expected = (Bits & Mask) == Mask ? 0u : uint64_t(-13);
      EXPECT_EQ(call(ServiceKind::FaccessAt, -100, Base, Mask), Expected);
      EXPECT_EQ(call(ServiceKind::FaccessAt2, -100, Base, Mask, 0x300),
                Expected);
    }
  };
  Check(4);
  M.UID = 1001;
  Check(2);
  M.GID = 70001;
  Check(2);
  F.DynamicProc->Groups->clear();
  Check(1);
  path("");
  EXPECT_EQ(call(ServiceKind::FaccessAt2, -100, Base, 7, 0x1000), 0u);
  EXPECT_EQ(call(ServiceKind::FaccessAt2, 99, Base, 1, 0x1000), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::FaccessAt2, 99, 1, 8, 0x1000), uint64_t(-22));
}

TEST_P(LinuxFileNamespace, FchmodAt2EmptyPathUsesObjectsWithoutProcLinks) {
  enableFileRename(Options);
  auto &F = *Options.LinuxFiles;
  F.DynamicProcFDs = false;
  F.WorkingDirectory = "/files";
  F.SymbolicLinks["/mode-link"] = {'a'};
  const auto NoFollow = GetParam() == GuestArchitecture::X64
                            ? linux_model::OpenNoFollowX64
                            : linux_model::OpenNoFollowARM64;
  const auto Link =
      openResult("/mode-link", linux_model::OpenPathOnly | NoFollow);
  ASSERT_EQ(Link, 3u);
  path("");
  EXPECT_EQ(call(ServiceKind::FchmodAt2, *Link, Base, 0600, 0x1000),
            uint64_t(-95));
  EXPECT_EQ(call(ServiceKind::FchmodAt2, -100, Base, 0000, 0x1000), 0u);
  EXPECT_EQ(openResult("/files/data"), uint64_t(-13));
  path("");
  EXPECT_EQ(call(ServiceKind::FchmodAt2, -100, Base, 0700, 0x1000), 0u);
  auto FD = openResult("/files/data", linux_model::OpenPathOnly);
  ASSERT_EQ(FD, 4u);
  path("");
  EXPECT_EQ(call(ServiceKind::FchmodAt2, *FD, Base, 0400, 0x1100), 0u);
  EXPECT_EQ(openResult("/files/data", 1), uint64_t(-13));
}

TEST_P(LinuxFileNamespace, FileModeChangesNeedTrackedMetadataAndRealtime) {
  auto FD = open("/files/data");
  const auto Before = stat(FD);
  EXPECT_EQ(call(ServiceKind::Fchmod, FD, 0), std::nullopt);
  EXPECT_EQ(stat(FD), Before);
  enableFileRename(Options);
  Options.LinuxTime.reset();
  auto Tracked = stat(FD);
  EXPECT_EQ(call(ServiceKind::Fchmod, FD, 0), std::nullopt);
  EXPECT_EQ(stat(FD), Tracked);
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  EXPECT_EQ(call(ServiceKind::Fchmod, FD, 04755), std::nullopt);
  EXPECT_EQ(stat(FD), Tracked);
}

TEST_P(LinuxFileNamespace, FileModeChangesCheckOwnerGroupAndFutureOpens) {
  enableFileRename(Options);
  auto FD = open("/files/data", 2);
  auto Dir = open("/files");
  auto ModeAt = GetParam() == GuestArchitecture::X64 ? 24 : 16;
  auto Mode = [&](uint64_t Number) {
    return llvm::support::endian::read32le(stat(Number).data() + ModeAt);
  };
  EXPECT_EQ(call(ServiceKind::Fchmod, Dir, 02755), 0u);
  EXPECT_EQ(Mode(Dir), 0040755u);
  EXPECT_EQ(call(ServiceKind::Fchmod, FD, 0), 0u);
  EXPECT_EQ(Mode(FD), 0100000u);
  EXPECT_EQ(openResult("/files/data"), uint64_t(-13));
  EXPECT_EQ(call(ServiceKind::Truncate, Base, 0), uint64_t(-13));
  EXPECT_EQ(call(ServiceKind::Ftruncate, FD, 1), 0u);
  EXPECT_EQ(call(ServiceKind::FchmodAt, 999, Base, 0600), 0u);
  EXPECT_EQ(Mode(FD), 0100600u);
  EXPECT_EQ(openResult("/files/data", 2), 5u);
}

TEST_P(LinuxFileNamespace, StatxImportsTheWholeNameBeforeWritingTheResult) {
  const auto FD = open("/files/data");
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 2, 0), 2u);
  ASSERT_EQ(call(ServiceKind::Statx, 999, Base, 0, 0xfff, Base), 0u);
  const auto First = bytes(Base, 256);
  EXPECT_EQ(llvm::support::endian::read32le(First.data()), 0x7ffu);
  EXPECT_EQ(llvm::support::endian::read64le(First.data() + 32), 42u);
  EXPECT_EQ(llvm::support::endian::read64le(First.data() + 40), 3u);
  path("");
  ASSERT_EQ(call(ServiceKind::Statx, FD, Base, 0x1000, 0, Base + 512), 0u);
  EXPECT_EQ(bytes(Base + 512, 256), First);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 2u);
  EXPECT_EQ(call(ServiceKind::FaccessAt2, FD, Base, 0, 0x1200), 0u);
  EXPECT_EQ(call(ServiceKind::FaccessAt2, FD, Base, 0, 0x4000), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Statx, FD, 1, 0x6000, 0, Base + 512),
            uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Statx, FD, 1, 0, 0x80000000, Base + 512),
            uint64_t(-22));
  EXPECT_FALSE(call(ServiceKind::Statx, FD, 0, 0x1000, 0, Base + 512));
  EXPECT_FALSE(call(ServiceKind::Statx, FD, Base, 0x3000, 0, Base + 512));
  EXPECT_EQ(bytes(Base + 512, 256), First);
}

TEST_P(LinuxFileNamespace, StatxRejectsMixedPermissionsWithoutWritingAPrefix) {
  path("/files/data");
  auto Before = bytes(Base + 8192 - 128, 128);
  EXPECT_FALSE(call(ServiceKind::Statx, uint64_t(-100), Base, 0, 0x7ff,
                    Base + 8192 - 128));
  EXPECT_EQ(bytes(Base + 8192 - 128, 128), Before);
}

TEST_P(LinuxFileNamespace, FileTransferPublishesBothOffsetsAfterLateFault) {
  trackWrites();
  const auto In = open("/files/data"), Out = open("/files/data", 2);
  constexpr uint64_t Src = Base + 4096, Dst = Base + 512;
  llvm::cantFail(cpu().writeInteger(Src, 0, 8));
  llvm::cantFail(cpu().writeInteger(Dst, 4, 8));
  llvm::cantFail(
      cpu().addressSpace()->protect(Src, 4096, Read | UserAccessible));

  // The copy succeeds before the failed offset store. The second explicit
  // cursor still advances, while the open descriptions retain their offsets.
  EXPECT_EQ(call(ServiceKind::CopyFileRange, In, Src, Out, Dst, 2),
            uint64_t(-14));
  EXPECT_EQ(llvm::support::endian::read64le(bytes(Dst, 8).data()), 6u);
  EXPECT_EQ(call(ServiceKind::Lseek, In, 0, 1), 0u);
  EXPECT_EQ(call(ServiceKind::Lseek, Out, 0, 1), 0u);
  EXPECT_EQ(call(ServiceKind::PRead, In, Base + 64, 8, 0), 6u);
  EXPECT_EQ(bytes(Base + 64, 6),
            (std::vector<uint8_t>{'a', 'b', 'c', 0, 'a', 'b'}));

  ASSERT_EQ(call(ServiceKind::Lseek, Out, 6, 0), 6u);
  EXPECT_EQ(call(ServiceKind::Sendfile, Out, In, Src, 1), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::Lseek, Out, 0, 1), 7u);
  EXPECT_EQ(call(ServiceKind::Lseek, In, 0, 1), 0u);
  EXPECT_EQ(call(ServiceKind::PRead, In, Base + 64, 1, 6), 1u);
  EXPECT_EQ(bytes(Base + 64, 1)[0], 'a');

  // Only sendfile writes an explicit offset back after a zero result or
  // descriptor error. Both services must reject a failed input fetch.
  EXPECT_EQ(call(ServiceKind::Sendfile, Out, In, Src, 0), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::Sendfile, Out, 99, Src, 1), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::CopyFileRange, In, Src, Out, 0, 0), 0u);
  EXPECT_EQ(call(ServiceKind::CopyFileRange, 99, 1, Out, 0, 1), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::CopyFileRange, In, 1, Out, 0, 1), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::Sendfile, Out, 99, 1, 1), uint64_t(-14));
}

TEST_P(LinuxFileNamespace, FileTransferChecksOverlapAndReservationBeforeWrite) {
  const auto In = open("/files/data"), Out = open("/files/data", 2);
  ASSERT_EQ(call(ServiceKind::Lseek, Out, 1, 0), 1u);
  EXPECT_EQ(call(ServiceKind::CopyFileRange, In, 0, Out, 0, 2), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Lseek, Out, 0, 1), 1u);
  EXPECT_EQ(call(ServiceKind::Lseek, In, 0, 1), 0u);

  ASSERT_EQ(call(ServiceKind::Lseek, Out, 8191, 0), 8191u);
  EXPECT_FALSE(call(ServiceKind::CopyFileRange, In, 0, Out, 0, 2));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  EXPECT_EQ(call(ServiceKind::Lseek, Out, 0, 1), 8191u);
  EXPECT_EQ(call(ServiceKind::Lseek, In, 0, 1), 0u);
  EXPECT_EQ(call(ServiceKind::PRead, In, Base + 64, 8, 0), 3u);
  EXPECT_EQ(bytes(Base + 64, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
}

TEST_P(LinuxFileNamespace, FileTransferTreatsCrossDeviceCopiesSeparately) {
  Options.LinuxFiles->Files["/files/input"] = {'x', 'y'};
  auto M = Options.LinuxFiles->Metadata.at("/files/data");
  ++M.Device;
  ++M.Inode;
  M.Size = 2;
  Options.LinuxFiles->Metadata["/files/input"] = M;
  const auto In = open("/files/input"), Out = open("/files/data", 2);
  EXPECT_EQ(call(ServiceKind::CopyFileRange, In, 0, Out, 0, 2), uint64_t(-18));
  EXPECT_EQ(call(ServiceKind::Sendfile, Out, In, 0, 2), 2u);
  EXPECT_EQ(call(ServiceKind::PRead, Out, Base + 64, 8, 0), 3u);
  EXPECT_EQ(bytes(Base + 64, 3), (std::vector<uint8_t>{'x', 'y', 'c'}));
}

TEST_P(LinuxFileNamespace, RenamePreservesOpenObjectIdentityAndLiveNamespace) {
  enableFileRename(Options);
  auto Valid = linux_model::validateFileOptions(*Options.LinuxFiles);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  auto paths = [&](const char *Old, const char *New) {
    path(Old);
    llvm::StringRef S(New);
    std::vector<uint8_t> V(S.begin(), S.end());
    V.push_back(0);
    llvm::cantFail(cpu().write(Base + 128, V));
  };
  auto renameAt = [&] {
    return llvm::cantFail(
        Kernel->handle({0,
                        GetParam() == GuestArchitecture::X64 ? 264u : 38u,
                        {UINT64_MAX, Base, UINT64_MAX, Base + 128, 0, 0},
                        {}}));
  };
  auto fd = open("/files/data", 2);
  ASSERT_EQ(fd, 3u);
  EXPECT_EQ(call(ServiceKind::Read, fd, Base + 512, 1), 1u);
  EXPECT_EQ(call(ServiceKind::Dup, fd), 4u);
  EXPECT_EQ(call(ServiceKind::Fstat, fd, Base + 1024), 0u);
  auto expected =
      bytes(Base + 1024, GetParam() == GuestArchitecture::X64 ? 144 : 128);
  llvm::support::endian::write64le(expected.data() + 104, 100);
  llvm::support::endian::write64le(expected.data() + 112, 123);
  path("/files");
  EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 4096, 0),
            0u);
  auto expectedDirectory = bytes(Base + 4096, expected.size());
  for (unsigned offset : {88u, 104u}) {
    llvm::support::endian::write64le(expectedDirectory.data() + offset, 100);
    llvm::support::endian::write64le(expectedDirectory.data() + offset + 8,
                                     123);
  }
  paths("/files/data", "/files/moved");
  auto guard = bytes(Base, 8192);
  EXPECT_EQ(renameAt(), 0u);
  EXPECT_EQ(bytes(Base, 8192), guard);
  EXPECT_EQ(call(ServiceKind::Fstat, fd, Base + 1536), 0u);
  EXPECT_EQ(bytes(Base + 1536, expected.size()), expected);
  path("/files");
  EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 4608, 0),
            0u);
  EXPECT_EQ(bytes(Base + 4608, expectedDirectory.size()), expectedDirectory);
  path("/files/moved");
  EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 5120, 0),
            0u);
  EXPECT_EQ(bytes(Base + 5120, expected.size()), expected);
  EXPECT_EQ(open("/files/data"), uint64_t(-2));
  auto independent = open("/files/moved");
  ASSERT_EQ(independent, 5u);
  EXPECT_EQ(call(ServiceKind::Read, independent, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
  EXPECT_EQ(call(ServiceKind::Read, 4, Base + 512, 1), 1u);
  EXPECT_EQ(bytes(Base + 512, 1), (std::vector<uint8_t>{'b'}));
  llvm::cantFail(cpu().write(Base + 512, {'Z'}));
  EXPECT_EQ(call(ServiceKind::Write, fd, Base + 512, 1), 1u);
  EXPECT_EQ(call(ServiceKind::Lseek, independent, 0, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Read, independent, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'Z'}));
  path("/proc/self/fd/3");
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, uint64_t(-100), Base, Base + 512, 64),
            12u);
  EXPECT_EQ(bytes(Base + 512, 12),
            (std::vector<uint8_t>{'/', 'f', 'i', 'l', 'e', 's', '/', 'm', 'o',
                                  'v', 'e', 'd'}));
  const unsigned directoryFlag =
      GetParam() == GuestArchitecture::X64 ? 0x10000 : 0x4000;
  auto directory = open("/files", directoryFlag);
  ASSERT_EQ(directory, 6u);
  auto count = call(ServiceKind::Getdents64, directory, Base + 2048, 512);
  ASSERT_TRUE(count);
  ASSERT_LE(*count, 512u);
  auto entries = bytes(Base + 2048, *count);
  std::vector<std::string> names;
  for (size_t at = 0; at < entries.size();) {
    auto size = llvm::support::endian::read16le(entries.data() + at + 16);
    ASSERT_GE(size, 24u);
    ASSERT_LE(at + size, entries.size());
    names.emplace_back(
        reinterpret_cast<const char *>(entries.data() + at + 19));
    if (names.back() == "moved")
      EXPECT_EQ(llvm::support::endian::read64le(entries.data() + at), 42u);
    at += size;
  }
  EXPECT_EQ(names, (std::vector<std::string>{".", "..", "moved"}));
  EXPECT_EQ(call(ServiceKind::Close, directory), 0u);
  paths("/files/moved", "/files/data");
  if (GetParam() == GuestArchitecture::X64)
    EXPECT_EQ(llvm::cantFail(
                  Kernel->handle({0, 82, {Base, Base + 128, 0, 0, 0, 0}, {}})),
              0u);
  else
    EXPECT_EQ(renameAt(), 0u);
  paths("/files/data", "/files/moved");
  guard = bytes(Base, 8192);
  EXPECT_FALSE(renameAt());
  EXPECT_NE(Report.Diagnostic.find("reservation exhausted"), std::string::npos);
  EXPECT_EQ(bytes(Base, 8192), guard);
  EXPECT_EQ(open("/files/moved"), uint64_t(-2));
  EXPECT_EQ(call(ServiceKind::Lseek, independent, 0, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Read, independent, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'Z'}));
}

TEST_P(LinuxFileNamespace, RenameRefusalsPreserveBothNamesAndGuestBytes) {
  enableFileRename(Options);
  const auto initial = Options;
  for (unsigned mode = 0; mode != 13; ++mode) {
    SCOPED_TRACE(mode);
    Options = initial;
    auto &F = *Options.LinuxFiles;
    const char *source = "/files/data", *target = "/files/moved";
    if (mode == 0)
      F.FileRenames.reset();
    if (mode == 1)
      Options.LinuxTime.reset();
    if (mode == 2)
      F.TrackWriteMetadata.clear();
    if (mode == 3) {
      F.Files[target] = {};
      F.DirectoryCreation->Parents.at("/files").Size = 80;
    }
    if (mode == 4)
      target = "/files/data";
    if (mode == 5)
      target = "/empty/moved";
    if (mode == 6)
      source = "files/data";
    if (mode == 7)
      source = "/files/missing";
    if (mode == 8)
      F.Metadata.at(source).LinkCount = 2;
    if (mode == 9)
      F.DirectoryCreation->Parents.at("/files").Mode = 0040500;
    if (mode == 10)
      F.DirectoryCreation->Parents.at("/files").Device = 8;
    auto Valid = linux_model::validateFileOptions(F);
    ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
    Kernel = std::make_unique<linux_model::LinuxServices>(
        cpu(), Layout, Base + 8192, Options, Report);
    if (mode == 11) {
      const unsigned directoryFlag =
          GetParam() == GuestArchitecture::X64 ? 0x10000 : 0x4000;
      ASSERT_EQ(open("/files", directoryFlag), 3u);
      ASSERT_EQ(call(ServiceKind::Getdents64, 3, Base + 2048, 24), 24u);
    }
    path("/files/data");
    ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
              0u);
    auto metadata =
        bytes(Base + 1024, GetParam() == GuestArchitecture::X64 ? 144 : 128);
    path(source);
    llvm::StringRef S(target);
    std::vector<uint8_t> V(S.begin(), S.end());
    V.push_back(0);
    llvm::cantFail(cpu().write(Base + 128, V));
    auto before = bytes(Base, 8192);
    EXPECT_FALSE(call(ServiceKind::Rename, Base, mode == 12 ? 0 : Base + 128));
    EXPECT_EQ(Report.Stop, ProcessStopReason::UnsupportedService);
    EXPECT_EQ(bytes(Base, 8192), before);
    path("/files/data");
    EXPECT_EQ(call(ServiceKind::Access, Base, 0), 0u);
    EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1536, 0),
              0u);
    EXPECT_EQ(bytes(Base + 1536, metadata.size()), metadata);
    path("/files/moved");
    EXPECT_EQ(call(ServiceKind::Access, Base, 0),
              mode == 3 ? 0u : uint64_t(-2));
  }
}

TEST_P(LinuxFileNamespace, RenameAt2ChecksBothNamesBeforePublishingTheMove) {
  Options.LinuxFiles = fileReplacementTestInput();
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  llvm::cantFail(linux_model::validateFileOptions(*Options.LinuxFiles));
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  auto A = open("/fixture/data", 2);
  auto B = open("/fixture/moved", 2);
  auto Dir =
      open("/fixture", GetParam() == GuestArchitecture::X64 ? 0x10000 : 0x4000);
  auto put = [&](unsigned Offset, llvm::StringRef Name) {
    std::vector<uint8_t> Value(Name.begin(), Name.end());
    Value.push_back(0);
    llvm::cantFail(cpu().write(Base + Offset, Value));
  };
  auto move = [&](uint64_t Flags) {
    return call(ServiceKind::RenameAt2, Dir, Base, Dir, Base + 128, Flags);
  };
  auto inode = [&](const char *Name) {
    auto FD = open(Name);
    uint64_t N = llvm::support::endian::read64le(stat(FD).data() + 8);
    EXPECT_EQ(call(ServiceKind::Close, FD), 0u);
    return N;
  };
  put(0, "data");
  put(128, "moved");
  const auto Source = stat(A), Destination = stat(B), Parent = stat(Dir);
  // The flags argument is an unsigned int, even for the raw LP64 syscall.
  EXPECT_EQ(move(0x100000001ULL), uint64_t(-17));
  for (unsigned Flags : {3u, 6u, 7u, 8u, 0x80000000u})
    EXPECT_EQ(move(Flags), uint64_t(-22));
  EXPECT_EQ(stat(A), Source);
  EXPECT_EQ(stat(B), Destination);
  EXPECT_EQ(stat(Dir), Parent);
  put(128, "absent");
  EXPECT_EQ(move(2), uint64_t(-2));
  put(0, "absent");
  put(128, "data");
  for (unsigned Flags : {0u, 1u, 2u})
    EXPECT_EQ(move(Flags), uint64_t(-2));
  put(0, "data");
  EXPECT_EQ(move(1), uint64_t(-17));
  EXPECT_EQ(move(2), 0u);
  EXPECT_EQ(stat(A), Source);
  put(128, "moved");
  ASSERT_EQ(move(2), 0u);
  EXPECT_EQ(inode("/fixture/data"), 43u);
  EXPECT_EQ(inode("/fixture/moved"), 42u);
  EXPECT_EQ(llvm::support::endian::read64le(stat(Dir).data() + 48), 80u);
  for (auto FD : {A, B}) {
    const auto Status = stat(FD);
    EXPECT_EQ(llvm::support::endian::read64le(Status.data() + 88), 5u);
    EXPECT_EQ(llvm::support::endian::read64le(Status.data() + 104), 100u);
    EXPECT_EQ(llvm::support::endian::read64le(Status.data() + 112), 123u);
  }
  put(0, "moved");
  put(128, "data");
  ASSERT_EQ(move(0), 0u);
  EXPECT_EQ(inode("/fixture/data"), 42u);
  EXPECT_EQ(openResult("/fixture/moved"), uint64_t(-2));
  EXPECT_EQ(llvm::support::endian::read64le(stat(Dir).data() + 48), 60u);
  const unsigned Links = GetParam() == GuestArchitecture::X64 ? 16 : 20;
  EXPECT_EQ(llvm::support::endian::read32le(stat(A).data() + Links), 1u);
  EXPECT_EQ(llvm::support::endian::read32le(stat(B).data() + Links), 0u);
  // Both successful mutations used one reservation. Neither rejection
  // nor a same-name no-op consumed one.
  put(0, "data");
  put(128, "moved");
  EXPECT_FALSE(move(1));
  EXPECT_NE(Report.Diagnostic.find("reservation exhausted"), std::string::npos);
}

TEST_P(LinuxFileNamespace, ReplacementRefusalsLeaveBothInodesUnchanged) {
  for (unsigned Mode = 0; Mode < 8; ++Mode) {
    SCOPED_TRACE(Mode);
    Options.LinuxFiles = fileReplacementTestInput();
    Options.LinuxTime.emplace().Clocks[0] = {100, 123};
    auto &F = *Options.LinuxFiles;
    auto &Dest = F.Metadata.at("/fixture/moved");
    if (Mode == 0)
      F.FileRenames->ReplaceExisting = false;
    if (Mode == 1)
      F.TrackWriteMetadata.erase("/fixture/moved");
    if (Mode == 2)
      Dest.LinkCount = 2;
    if (Mode == 3)
      Dest.Device = 8;
    if (Mode == 4) {
      auto &Parent = F.DirectoryCreation->Parents.at("/fixture");
      Parent.Mode = 0041777;
      Parent.UID = 123;
      Dest.UID = 456;
    }
    if (Mode == 5)
      Options.LinuxTime.reset();
    llvm::cantFail(linux_model::validateFileOptions(F));
    Kernel = std::make_unique<linux_model::LinuxServices>(
        cpu(), Layout, Base + 8192, Options, Report);
    auto A = open("/fixture/data"), B = open("/fixture/moved");
    auto Dir = open("/fixture",
                    GetParam() == GuestArchitecture::X64 ? 0x10000 : 0x4000);
    if (Mode == 6)
      ASSERT_EQ(call(ServiceKind::Getdents64, Dir, Base + 2048, 24), 24u);
    const auto S = stat(A), T = stat(B), D = stat(Dir);
    path("data");
    llvm::cantFail(cpu().write(Base + 128, {'m', 'o', 'v', 'e', 'd', 0}));
    const auto Before = bytes(Base, 8192);
    EXPECT_FALSE(call(ServiceKind::RenameAt2, Dir, Base, Dir, Base + 128,
                      Mode == 7  ? 4
                      : Mode % 2 ? 2
                                 : 0));
    EXPECT_EQ(bytes(Base, 8192), Before);
    EXPECT_EQ(stat(A), S);
    EXPECT_EQ(stat(B), T);
    EXPECT_EQ(stat(Dir), D);
    EXPECT_EQ(stat(open("/fixture/data")), S);
    EXPECT_EQ(stat(open("/fixture/moved")), T);
  }
}

TEST_P(LinuxFileNamespace, RenameFreedNamesCannotReuseTheMovedFilesInode) {
  enableFileRename(Options);
  auto Valid = linux_model::validateFileOptions(*Options.LinuxFiles);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  ASSERT_EQ(open("/files/data", 2), 3u);
  path("/files/data");
  llvm::cantFail(cpu().write(Base + 128, {'/', 'f', 'i', 'l', 'e', 's', '/',
                                          'm', 'o', 'v', 'e', 'd', 0}));
  ASSERT_EQ(call(ServiceKind::Rename, Base, Base + 128), 0u);
  ASSERT_EQ(call(ServiceKind::MkdirAt, uint64_t(-100), Base, 0755), 0u);
  ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
            0u);
  auto directory = bytes(Base + 1024, 128);
  EXPECT_NE(llvm::support::endian::read64le(directory.data() + 8), 42u);
  ASSERT_EQ(
      call(ServiceKind::FstatAt, uint64_t(-100), Base + 128, Base + 1536, 0),
      0u);
  ASSERT_EQ(call(ServiceKind::Fstat, 3, Base + 2048), 0u);
  EXPECT_EQ(bytes(Base + 1536, 128), bytes(Base + 2048, 128));
  EXPECT_EQ(llvm::support::endian::read64le(bytes(Base + 2048, 128).data() + 8),
            42u);
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
}

void enableFileUnlink(ProcessOptions &Options) {
  enableFileRename(Options);
  Options.LinuxFiles->FileUnlinks.emplace().Parents.insert("/files");
  Options.LinuxFiles->FileUnlinks->Limit = 1;
}

TEST_P(LinuxFileNamespace, SearchDeniedPreservesNamesAndMutationGrants) {
  enableFileUnlink(Options);
  auto &F = *Options.LinuxFiles;
  F.FileRenames->Limit = 1;
  auto &Parent = F.DirectoryCreation->Parents.at("/files");
  llvm::cantFail(linux_model::validateFileOptions(F));
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  path("/files/data");
  llvm::StringRef Target("/files/moved");
  std::vector<uint8_t> V(Target.begin(), Target.end());
  V.push_back(0);
  llvm::cantFail(cpu().write(Base + 128, V));
  ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
            0u);
  const auto Size = GetParam() == GuestArchitecture::X64 ? 144 : 128;
  auto Metadata = bytes(Base + 1024, Size);
  auto Before = bytes(Base, 8192);
  const auto Mode = Parent.Mode;
  for (auto Denied : {0040600u, 0040666u}) {
    Parent.Mode = Denied;
    EXPECT_EQ(call(ServiceKind::Rename, Base, Base + 128), uint64_t(-13));
    EXPECT_EQ(call(ServiceKind::Unlink, Base), uint64_t(-13));
    EXPECT_EQ(call(ServiceKind::Unlink, Base + 128), uint64_t(-13));
    EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1536, 0),
              uint64_t(-13));
    EXPECT_EQ(bytes(Base, 8192), Before);
  }
  Parent.Mode = Mode;
  ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1536, 0),
            0u);
  EXPECT_EQ(bytes(Base + 1536, Size), Metadata);
  EXPECT_EQ(call(ServiceKind::Access, Base + 128, 0), uint64_t(-2));
  ASSERT_EQ(call(ServiceKind::Rename, Base, Base + 128), 0u);
  ASSERT_EQ(call(ServiceKind::Unlink, Base + 128), 0u);
}

TEST_P(LinuxFileNamespace, ExtendedAttributesFollowFileIdentityAcrossRename) {
  enableFileUnlink(Options);
  Options.LinuxKernel.emplace().XAttrQueryImport =
      LinuxXAttrQueryImport::NameBeforeTarget;
  auto &A = Options.LinuxFiles->ExtendedAttributes["/files/data"];
  A.Queries["user.v"] = std::vector<uint8_t>{1, 0, 3};
  A.List = std::vector<std::string>{"user.v"};
  llvm::cantFail(linux_model::validateFileOptions(*Options.LinuxFiles));
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  const auto FD = open("/files/data");
  ASSERT_EQ(FD, 3u);
  auto Put = [&](uint64_t At, llvm::StringRef S) {
    std::vector<uint8_t> V(S.begin(), S.end());
    V.push_back(0);
    llvm::cantFail(cpu().write(At, V));
  };
  Put(Base + 128, "/files/moved");
  Put(Base + 256, "user.v");
  ASSERT_EQ(call(ServiceKind::Rename, Base, Base + 128), 0u);
  EXPECT_EQ(call(ServiceKind::ListXAttr, Base), uint64_t(-2));
  EXPECT_EQ(call(ServiceKind::ListXAttr, Base + 128), 7u);
  EXPECT_EQ(call(ServiceKind::FListXAttr, FD), 7u);
  EXPECT_EQ(call(ServiceKind::GetXAttr, Base + 128, Base + 256, Base + 256, 3),
            3u);
  EXPECT_EQ(bytes(Base + 256, 3), (std::vector<uint8_t>{1, 0, 3}));
  Put(Base + 256, "user.v");
  EXPECT_EQ(call(ServiceKind::FGetXAttr, FD, Base + 256, Base + 512, 8), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{1, 0, 3}));
  ASSERT_EQ(call(ServiceKind::Unlink, Base + 128), 0u);
  EXPECT_EQ(call(ServiceKind::ListXAttr, Base + 128), uint64_t(-2));
  EXPECT_EQ(call(ServiceKind::FListXAttr, FD), 7u);
  Put(Base + 256, "user.v");
  ASSERT_EQ(call(ServiceKind::FGetXAttr, FD, Base + 256, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{1, 0, 3}));
  ASSERT_EQ(call(ServiceKind::Close, FD), 0u);
  EXPECT_EQ(call(ServiceKind::FListXAttr, FD), uint64_t(-9));
}

TEST_P(LinuxFileNamespace, ExtendedAttributeWritesNeverInventPartialCopies) {
  Options.LinuxKernel.emplace().XAttrQueryImport =
      LinuxXAttrQueryImport::TargetBeforeName;
  auto &A = Options.LinuxFiles->ExtendedAttributes["/files/data"];
  A.Queries["user.v"] = std::vector<uint8_t>{1, 0, 3};
  A.List = std::vector<std::string>{"user.v"};
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  const auto FD = open("/files/data");
  path("user.v");
  const auto End = Base + 8190;
  const auto Before = bytes(End, 2);
  EXPECT_FALSE(call(ServiceKind::FGetXAttr, FD, Base, End, 3));
  EXPECT_EQ(bytes(End, 2), Before);
  EXPECT_FALSE(call(ServiceKind::FListXAttr, FD, End, 7));
  EXPECT_EQ(bytes(End, 2), Before);
}

TEST_P(LinuxFileNamespace, UnlinkClosedFileRetiresNameAndUpdatesParent) {
  enableFileUnlink(Options);
  auto &F = *Options.LinuxFiles;
  F.Files["/unrelated"] = {'z'};
  auto Valid = linux_model::validateFileOptions(F);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  auto unrelated = open("/unrelated");
  ASSERT_EQ(unrelated, 3u);
  auto fd = open("/files/data");
  ASSERT_EQ(fd, 4u);
  ASSERT_EQ(call(ServiceKind::Read, fd, Base + 512, 3), 3u);
  ASSERT_EQ(call(ServiceKind::Close, fd), 0u);
  path("/files");
  ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
            0u);
  auto expected =
      bytes(Base + 1024, GetParam() == GuestArchitecture::X64 ? 144 : 128);
  llvm::support::endian::write64le(expected.data() + 48, 40);
  for (unsigned offset : {88u, 104u}) {
    llvm::support::endian::write64le(expected.data() + offset, 100);
    llvm::support::endian::write64le(expected.data() + offset + 8, 123);
  }
  path("/files/data");
  auto guard = bytes(Base, 8192);
  ProcessServiceEvent raw{0,
                          GetParam() == GuestArchitecture::X64 ? 263u : 35u,
                          {UINT64_MAX, Base, 0xabcdef0000000000ULL, 0, 0, 0},
                          {}};
  EXPECT_EQ(llvm::cantFail(Kernel->handle(raw)), 0u);
  EXPECT_EQ(bytes(Base, 8192), guard);
  EXPECT_EQ(call(ServiceKind::Access, Base, 0), uint64_t(-2));
  EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1536, 0),
            uint64_t(-2));
  EXPECT_EQ(open("/files/data"), uint64_t(-2));
  // A missing-name failure does not consume another mutation reservation.
  path("/files/data");
  EXPECT_EQ(call(ServiceKind::Unlink, Base), uint64_t(-2));
  path("/files");
  EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1536, 0),
            0u);
  EXPECT_EQ(bytes(Base + 1536, expected.size()), expected);
  auto directory =
      open("/files", GetParam() == GuestArchitecture::X64 ? 0x10000 : 0x4000);
  ASSERT_EQ(directory, 4u);
  auto count = call(ServiceKind::Getdents64, directory, Base + 2048, 512);
  ASSERT_TRUE(count);
  ASSERT_LE(*count, 512u);
  auto entries = bytes(Base + 2048, *count);
  std::vector<std::string> names;
  for (size_t at = 0; at < entries.size();) {
    auto size = llvm::support::endian::read16le(entries.data() + at + 16);
    ASSERT_GE(size, 24u);
    ASSERT_LE(at + size, entries.size());
    names.emplace_back(
        reinterpret_cast<const char *>(entries.data() + at + 19));
    at += size;
  }
  EXPECT_EQ(names, (std::vector<std::string>{".", ".."}));
  EXPECT_EQ(call(ServiceKind::Close, directory), 0u);
  EXPECT_EQ(call(ServiceKind::Read, unrelated, Base + 512, 1), 1u);
  EXPECT_EQ(bytes(Base + 512, 1), (std::vector<uint8_t>{'z'}));
  path("/files/data");
  EXPECT_FALSE(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0101));
  EXPECT_NE(Report.Diagnostic.find("creation requires"), std::string::npos);
}

TEST_P(LinuxFileNamespace, UnlinkRefusalsPreserveNamesMetadataAndGuestBytes) {
  enableFileUnlink(Options);
  const auto initial = Options;
  for (unsigned mode = 0; mode != 13; ++mode) {
    SCOPED_TRACE(mode);
    Options = initial;
    auto &F = *Options.LinuxFiles;
    auto &M = F.Metadata.at("/files/data");
    auto &D = F.DirectoryCreation->Parents.at("/files");
    // Mode 9 holds an open alias while the mutation grant is absent.
    if (mode == 0 || mode == 9)
      F.FileUnlinks.reset();
    if (mode == 1) {
      auto other = directorySnapshot();
      other.Inode = 92;
      F.DirectoryCreation->Parents["/empty"] = other;
      F.FileUnlinks->Parents = {"/empty"};
    }
    if (mode == 2)
      F.TrackWriteMetadata.clear();
    if (mode == 3)
      M.LinkCount = 2;
    if (mode == 4)
      M.Device = 8;
    if (mode == 5)
      D.Mode = 0040555;
    if (mode == 6) {
      D.Mode = 0041777;
      D.UID = 1001;
      M.UID = 1002;
    }
    if (mode == 7) {
      D.UID = 1001;
      D.Mode = 0040775;
    }
    if (mode == 8)
      M.BlockSize = 16384;
    if (mode == 11) {
      F.DynamicProc = LinuxProcOptions{"fixture", 12};
      F.DynamicProc->Mappings.push_back(
          {Base, 4096, 0, 42, 7, false, "/files/data"});
    }
    if (mode == 12)
      Options.LinuxTime.reset();
    auto Valid = linux_model::validateFileOptions(F);
    ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
    Kernel = std::make_unique<linux_model::LinuxServices>(
        cpu(), Layout, Base + 8192, Options, Report);
    if (mode == 9) {
      ASSERT_EQ(open("/files/data"), 3u);
      ASSERT_EQ(call(ServiceKind::Read, 3, Base + 512, 1), 1u);
      ASSERT_EQ(call(ServiceKind::Dup, 3), 4u);
      ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
    }
    if (mode == 10) {
      ASSERT_EQ(open("/files",
                     GetParam() == GuestArchitecture::X64 ? 0x10000 : 0x4000),
                3u);
      ASSERT_EQ(call(ServiceKind::Getdents64, 3, Base + 2048, 24), 24u);
    }
    path("/files");
    ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
              0u);
    auto directory =
        bytes(Base + 1024, GetParam() == GuestArchitecture::X64 ? 144 : 128);
    path("/files/data");
    ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1536, 0),
              0u);
    auto metadata = bytes(Base + 1536, directory.size());
    auto guard = bytes(Base, 8192);
    EXPECT_FALSE(call(ServiceKind::Unlink, Base));
    EXPECT_EQ(Report.Stop, ProcessStopReason::UnsupportedService);
    EXPECT_EQ(bytes(Base, 8192), guard);
    EXPECT_EQ(call(ServiceKind::Access, Base, 0), 0u);
    EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 2048, 0),
              0u);
    EXPECT_EQ(bytes(Base + 2048, metadata.size()), metadata);
    path("/files");
    EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 2560, 0),
              0u);
    EXPECT_EQ(bytes(Base + 2560, directory.size()), directory);
    if (mode == 9) {
      EXPECT_EQ(call(ServiceKind::Read, 4, Base + 512, 2), 2u);
      EXPECT_EQ(bytes(Base + 512, 2), (std::vector<uint8_t>{'b', 'c'}));
    }
  }
}

TEST_P(LinuxFileNamespace, UnlinkReservationIsSeparateAndKeepsTheSecondFile) {
  enableFileUnlink(Options);
  auto &F = *Options.LinuxFiles;
  F.Files["/files/second"] = F.Files.at("/files/data");
  F.WriteLimits["/files/second"] = 8192;
  F.TrackWriteMetadata.insert("/files/second");
  F.Metadata["/files/second"] = F.Metadata.at("/files/data");
  F.Metadata.at("/files/second").Inode = 43;
  F.DirectoryCreation->Parents.at("/files").Size = 80;
  auto Valid = linux_model::validateFileOptions(F);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  path("/absent");
  ASSERT_EQ(call(ServiceKind::Unlink, Base), uint64_t(-2));
  path("/files/data");
  ASSERT_EQ(call(ServiceKind::Unlink, Base), 0u);
  path("/files/second");
  auto guard = bytes(Base, 8192);
  EXPECT_FALSE(call(ServiceKind::Unlink, Base));
  EXPECT_NE(Report.Diagnostic.find("reservation exhausted"), std::string::npos);
  EXPECT_EQ(bytes(Base, 8192), guard);
  EXPECT_EQ(call(ServiceKind::Access, Base, 0), 0u);
  path("/files");
  ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
            0u);
  EXPECT_EQ(
      llvm::support::endian::read64le(bytes(Base + 1024, 128).data() + 48),
      60u);
}

TEST_P(LinuxFileNamespace, UnlinkUsesRenamedIdentityAndAdmitsStickyOwners) {
  enableFileUnlink(Options);
  const auto initial = Options;
  for (bool parent_owner : {false, true}) {
    Options = initial;
    auto &F = *Options.LinuxFiles;
    auto &D = F.DirectoryCreation->Parents.at("/files");
    D.Mode = 0041777;
    D.UID = parent_owner ? 1000 : 1001;
    F.Metadata.at("/files/data").UID = parent_owner ? 1001 : 1000;
    Kernel = std::make_unique<linux_model::LinuxServices>(
        cpu(), Layout, Base + 8192, Options, Report);
    path("/files/data");
    const char target[] = "/files/moved";
    llvm::cantFail(cpu().write(
        Base + 128,
        llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(target),
                                sizeof(target))));
    ASSERT_EQ(call(ServiceKind::Rename, Base, Base + 128), 0u);
    ASSERT_EQ(call(ServiceKind::Unlink, Base + 128), 0u);
    EXPECT_EQ(open("/files/data"), uint64_t(-2));
    EXPECT_EQ(open("/files/moved"), uint64_t(-2));
    path("/files");
    EXPECT_EQ(call(ServiceKind::Access, Base, 0), 0u);
  }
}

void enableFileCreation(ProcessOptions &Options, const std::string &Path,
                        uint64_t Limit) {
  enableFileUnlink(Options);
  Options.LinuxFiles->FileCreations.emplace().Files[Path] = {Limit};
  auto Empty = directorySnapshot();
  Empty.Inode = 92;
  Options.LinuxFiles->DirectoryCreation->Parents["/empty"] = Empty;
}

TEST_P(LinuxFileNamespace, CreationQuerySurvivesNameLossAndDescriptorReuse) {
  enableFileCreation(Options, "/empty/new", 8);
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android17_6_18;
  Options.LinuxFiles->FileUnlinks->Parents.insert("/empty");
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  path("/empty/new");
  ASSERT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0302, 0600), 3u);
  ASSERT_EQ(call(ServiceKind::Dup, 3), 4u);
  ASSERT_EQ(openResult("/empty/new"), 5u);
  ASSERT_EQ(call(ServiceKind::Unlink, Base), 0u);
  ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
  ASSERT_EQ(openResult("/files/data"), 3u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 1028), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 4, 1028), 1u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 5, 1028), 0u);
  EXPECT_FALSE(call(ServiceKind::Fcntl, 1, 1028));
  EXPECT_NE(Report.Diagnostic.find("open history"), std::string::npos);
}

TEST_P(LinuxFileNamespace, OpenAt2ChecksSizedArgumentsBeforeNames) {
  using namespace linux_model;
  constexpr uint64_t H = Base + 4096;
  auto Request = [&](uint64_t At, uint64_t Size, uint64_t Name = 1) {
    return call(ServiceKind::OpenAt2, uint64_t(-100), Name, At, Size);
  };
  auto Store = [&](uint64_t Flags, uint64_t Mode, uint64_t Resolve) {
    llvm::cantFail(cpu().writeInteger(H, Flags, 8));
    llvm::cantFail(cpu().writeInteger(H + 8, Mode, 8));
    llvm::cantFail(cpu().writeInteger(H + 16, Resolve, 8));
  };
  EXPECT_EQ(Request(0, 23), uint64_t(-22));
  EXPECT_EQ(Request(0, 4097), uint64_t(-7));
  EXPECT_EQ(Request(UINT64_MAX - 8, 24), uint64_t(-14));
  EXPECT_EQ(Request(H + 4096 - 23, 24), uint64_t(-14));
  EXPECT_EQ(Request(H + 4096 - 24, 25), uint64_t(-14));
  Store(0, 0, 0);
  llvm::cantFail(cpu().writeInteger(H + 4095, 1, 1));
  EXPECT_EQ(Request(H, 4096), uint64_t(-7));
  EXPECT_EQ(Request(H, 4095), uint64_t(-14));
  llvm::cantFail(cpu().writeInteger(H + 4095, 0, 1));
  path("/files/data");
  EXPECT_EQ(Request(H, 4096, Base), 3u);
  EXPECT_EQ(Request(H + 4096 - 24, 24, Base), 4u);
  Store(0, 0, 1ULL << 32);
  EXPECT_EQ(Request(H, 24), uint64_t(-22));
  Store(OpenCreate, 010000, 0);
  EXPECT_EQ(Request(H, 24), uint64_t(-22));
  Store(OpenPathOnly | OpenNonBlock, 0, 0);
  EXPECT_EQ(Request(H, 24), uint64_t(-22));
  Store(OpenTruncate, 0, 32);
  EXPECT_EQ(Request(H, 24), uint64_t(-11));
  const auto Directory = GetParam() == GuestArchitecture::AArch64
                             ? OpenDirectoryARM64
                             : OpenDirectoryX64;
  Store(Directory | OpenCreate, 0, 0);
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android14_6_1;
  EXPECT_EQ(Request(H, 24), uint64_t(-22));
  Store(0, 0, 0);
  EXPECT_EQ(Request(H, 24, Base), 5u);
}

TEST_P(LinuxFileNamespace, OpenAt2WalksCatalogueLinksWithinTheSelectedRoot) {
  using namespace linux_model;
  auto &F = *Options.LinuxFiles;
  F.WorkingDirectory = "/empty";
  F.Files["/data"] = {'o'};
  auto Link = [&](const std::string &Name, llvm::StringRef Target) {
    F.SymbolicLinks["/files/" + Name] =
        std::vector<uint8_t>(Target.begin(), Target.end());
  };
  Link("absolute", "/data");
  Link("relative", "data");
  Link("loop", "loop");
  Link("dot", ".");
  Link("parent", "../data");
  Link("missing", "unknown/../data");
  for (unsigned I = 0; I <= 40; ++I)
    Link(std::to_string(I), I == 40 ? "data" : std::to_string(I + 1));
  Kernel = std::make_unique<LinuxServices>(cpu(), Layout, Base + 8192, Options,
                                           Report);
  const auto Dir = open("/files", OpenPathOnly);
  ASSERT_EQ(Dir, 3u);
  auto Request = [&](const char *Name, uint64_t Resolve, uint32_t Flags = 0) {
    path(Name);
    llvm::cantFail(cpu().writeInteger(Base + 512, Flags, 8));
    llvm::cantFail(cpu().writeInteger(Base + 520, 0, 8));
    llvm::cantFail(cpu().writeInteger(Base + 528, Resolve, 8));
    return call(ServiceKind::OpenAt2, Dir, Base, Base + 512, 24);
  };
  constexpr uint64_t NoXDev = 1, NoMagic = 2, NoLinks = 4, Beneath = 8,
                     InRoot = 16, Cached = 32;
  EXPECT_EQ(Request("/files/data", Beneath), uint64_t(-18));
  EXPECT_EQ(Request("absolute", Beneath), uint64_t(-18));
  EXPECT_EQ(Request("parent", Beneath), uint64_t(-18));
  EXPECT_EQ(Request("missing", InRoot), uint64_t(-2));
  EXPECT_EQ(Request("relative/..", InRoot), uint64_t(-20));
  EXPECT_EQ(Request("dot/data", NoLinks), uint64_t(-40));
  EXPECT_EQ(Request("loop", 0), uint64_t(-40));
  EXPECT_EQ(Request("0", 0), uint64_t(-40));
  EXPECT_EQ(Request("/proc/self/fd/3", NoXDev), uint64_t(-18));
  EXPECT_EQ(Request("/proc/self/fd/3", NoMagic), uint64_t(-40));
  EXPECT_EQ(Request("absent", Cached), uint64_t(-11));
  EXPECT_EQ(Request("absent/", 0, OpenCreate), uint64_t(-21));
  EXPECT_EQ(Request("relative/", NoLinks, OpenCreate), uint64_t(-21));
  EXPECT_EQ(Request("absent/new/", 0, OpenCreate), uint64_t(-2));
  EXPECT_EQ(Request("data/new/", 0, OpenCreate), uint64_t(-20));
  EXPECT_EQ(Request("./", 0, OpenCreate | OpenExclusive), uint64_t(-17));
  auto ExpectFirst = [&](const char *Name, uint64_t Scope, uint8_t Byte) {
    SCOPED_TRACE(Name);
    auto FD = Request(Name, Scope);
    ASSERT_EQ(FD, 4u);
    ASSERT_EQ(call(ServiceKind::Read, *FD, Base + 2048, 1), 1u);
    EXPECT_EQ(bytes(Base + 2048, 1)[0], Byte);
    EXPECT_EQ(call(ServiceKind::Close, *FD), 0u);
  };
  ExpectFirst("1", Beneath, 'a');
  ExpectFirst("dot/relative", NoMagic, 'a');
  ExpectFirst("parent", InRoot, 'a');
  ExpectFirst("parent", 0, 'o');
  ExpectFirst("absolute", 0, 'o');
  ExpectFirst("absolute", InRoot, 'a');
  ExpectFirst("/data", InRoot | Cached, 'a');
  ExpectFirst("data", NoLinks | Beneath, 'a');

  F.DynamicProc = LinuxProcOptions{"fixture", 12};
  const bool ARM = GetParam() == GuestArchitecture::AArch64;
  const auto NoFollow = ARM ? OpenNoFollowARM64 : OpenNoFollowX64;
  const auto Directory = ARM ? OpenDirectoryARM64 : OpenDirectoryX64;
  for (const auto *Name : {"/proc/self", "/proc/thread-self"}) {
    SCOPED_TRACE(Name);
    EXPECT_EQ(Request(Name, 0, NoFollow), uint64_t(-40));
    EXPECT_EQ(Request(Name, NoLinks, NoFollow | Directory), uint64_t(-20));
    auto LinkFD = Request(Name, NoLinks, NoFollow | OpenPathOnly);
    ASSERT_EQ(LinkFD, 4u);
    auto N =
        call(ServiceKind::ReadlinkAt, uint64_t(-100), Base, Base + 128, 64);
    ASSERT_TRUE(N && *N > 0 && *N <= 64);
    path("");
    ASSERT_EQ(call(ServiceKind::ReadlinkAt, *LinkFD, Base, Base + 256, 64), N);
    EXPECT_EQ(bytes(Base + 128, *N), bytes(Base + 256, *N));
    EXPECT_EQ(call(ServiceKind::Close, *LinkFD), 0u);
  }
}

TEST_P(LinuxFileNamespace, MemFDRequiresPositiveBoundedReservations) {
  auto &F = *Options.LinuxFiles;
  path("test");
  EXPECT_EQ(call(ServiceKind::MemFDCreate, Base, 0), std::nullopt);
  for (auto M :
       {LinuxMemFDOptions{7, 0, 1}, LinuxMemFDOptions{7, 1, 0},
        LinuxMemFDOptions{7, 1, 65}, LinuxMemFDOptions{7, UINT64_MAX, 2},
        LinuxMemFDOptions{7, linux_model::FileByteLimit / 2, 2}}) {
    F.MemFD = M;
    auto Error = linux_model::validateFileOptions(F);
    EXPECT_TRUE(bool(Error));
    llvm::consumeError(std::move(Error));
  }
  F.MemFD = LinuxMemFDOptions{7, 4096, 64};
  llvm::cantFail(linux_model::validateFileOptions(F));
}

TEST_P(LinuxFileNamespace, MemFDNamesAreBoundedDisplaysAndNeverPaths) {
  trackWrites();
  auto &F = *Options.LinuxFiles;
  F.MemFD = LinuxMemFDOptions{7, 16384, 2};
  F.DescriptorLimit = 4;
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android17_6_18;
  path(std::string(250, 'a').c_str());
  EXPECT_EQ(call(ServiceKind::MemFDCreate, Base, 0), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::MemFDCreate, 1, 0), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::MemFDCreate, 1, 24), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::MemFDCreate, Base, 4), std::nullopt);
  const std::string Label = "a/b" + std::string(246, 'x');
  path(Label.c_str());
  ASSERT_EQ(call(ServiceKind::MemFDCreate, Base, 3), 3u);
  EXPECT_EQ(call(ServiceKind::MemFDCreate, Base, 0), uint64_t(-24));
  EXPECT_EQ(call(ServiceKind::MemFDCreate, 1, 0), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 1028), 0u);
  auto First = stat(3);
  EXPECT_EQ(llvm::support::endian::read64le(First.data()), 7u);
  const auto ModeAt = GetParam() == GuestArchitecture::X64 ? 24 : 16;
  const auto LinksAt = GetParam() == GuestArchitecture::X64 ? 16 : 20;
  EXPECT_EQ(llvm::support::endian::read32le(First.data() + ModeAt), 0100777u);
  EXPECT_EQ(llvm::support::endian::read32le(First.data() + LinksAt), 0u);
  path("/proc/self/fd/3");
  const std::string Target = "/memfd:" + Label + " (deleted)";
  ASSERT_EQ(
      call(ServiceKind::ReadlinkAt, uint64_t(-100), Base, Base + 512, 512),
      Target.size());
  EXPECT_EQ(bytes(Base + 512, Target.size()),
            std::vector<uint8_t>(Target.begin(), Target.end()));
  ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
  EXPECT_EQ(openResult(Target.c_str()), uint64_t(-2));
  path(Label.c_str());
  ASSERT_EQ(call(ServiceKind::MemFDCreate, Base, 8), 3u);
  auto Second = stat(3);
  EXPECT_NE(llvm::support::endian::read64le(First.data() + 8),
            llvm::support::endian::read64le(Second.data() + 8));
  EXPECT_EQ(llvm::support::endian::read32le(Second.data() + ModeAt), 0100666u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 1034), 32u);
  ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
  EXPECT_EQ(call(ServiceKind::MemFDCreate, Base, 0), std::nullopt);
}

TEST_P(LinuxFileNamespace, MemFDWritesTouchTimesBeforeCheckingSeals) {
  trackWrites();
  Options.LinuxFiles->MemFD = LinuxMemFDOptions{7, 4096, 3};
  path("time");
  vectors({{Base, 1}, {Base + 1, 2}});
  for (unsigned Seal : {4u, 8u, 16u}) {
    SCOPED_TRACE(Seal);
    Options.LinuxTime->Clocks[0] = {100, 123};
    ASSERT_EQ(call(ServiceKind::MemFDCreate, Base, 2), 3u);
    ASSERT_EQ(call(ServiceKind::Fcntl, 3, 1033, Seal | 4), 0u);
    auto Check = [&](uint64_t Time) {
      const auto S = stat(3);
      using llvm::support::endian::read64le;
      EXPECT_EQ(read64le(S.data() + 48), 0u);
      EXPECT_EQ(read64le(S.data() + 72), 100u);
      EXPECT_EQ(read64le(S.data() + 88), Time);
      EXPECT_EQ(read64le(S.data() + 104), Time);
    };
    Options.LinuxTime->Clocks[0] = {101, 321};
    EXPECT_EQ(call(ServiceKind::Write, 3, Base, 0), 0u);
    EXPECT_EQ(call(ServiceKind::Ftruncate, 3, 1), uint64_t(-1));
    EXPECT_EQ(call(ServiceKind::Fallocate, 3, 0, 0, 8), uint64_t(-1));
    Check(100);
    EXPECT_EQ(call(ServiceKind::Write, 3, Base, 1), uint64_t(-1));
    Check(101);
    Options.LinuxTime->Clocks[0] = {102, 456};
    EXPECT_EQ(call(ServiceKind::WriteV, 3, Base + 256, 2), uint64_t(-1));
    Check(102);
    ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
  }
}

TEST_P(LinuxFileNamespace, MemFDSealsCoverVectorsAndPartialPages) {
  trackWrites();
  Options.LinuxFiles->MemFD = LinuxMemFDOptions{7, 16384, 2};
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android14_6_1;
  path("");
  EXPECT_EQ(call(ServiceKind::MemFDCreate, Base, 8), uint64_t(-22));
  ASSERT_EQ(call(ServiceKind::MemFDCreate, Base, 2), 3u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 1033, 32), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 1033, 4), 0u);
  EXPECT_EQ(call(ServiceKind::Ftruncate, 3, 4103), uint64_t(-1));
  EXPECT_EQ(call(ServiceKind::Fallocate, 3, 1, 0, 1), uint64_t(-1));
  Options.LinuxKernel->GKI = AndroidGKIKernel::Android16_6_12;
  ASSERT_EQ(call(ServiceKind::MemFDCreate, Base, 2), 4u);
  ASSERT_EQ(call(ServiceKind::Ftruncate, 4, 4103), 0u);
  ASSERT_EQ(call(ServiceKind::Fcntl, 4, 1033, 4), 0u);
  ASSERT_EQ(call(ServiceKind::Dup, 4), 5u);
  vectors({{Base + 1024, 2052}, {Base + 1024, 2052}});
  EXPECT_EQ(call(ServiceKind::PWriteV, 5, Base + 256, 2, 0, 0), 4096u);
  EXPECT_EQ(call(ServiceKind::PWrite, 4, Base + 512, 8, 4096), uint64_t(-1));
  EXPECT_EQ(call(ServiceKind::PWrite, 4, Base + 512, 7, 4096), 7u);
  EXPECT_EQ(call(ServiceKind::PWrite, 4, Base + 512, 0, 8192), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 5, 1033, 32), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 4, 1034), 62u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 1034), 4u);
  EXPECT_EQ(call(ServiceKind::Fallocate, 4, 3, 0, 4096), uint64_t(-1));
  EXPECT_EQ(call(ServiceKind::Ftruncate, 5, 4096), uint64_t(-1));
  EXPECT_EQ(call(ServiceKind::Fcntl, 4, 1033, 1), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 4, 1033, 0x80), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Fcntl, 4, 1033, 0), uint64_t(-1));
  EXPECT_EQ(llvm::support::endian::read64le(stat(4).data() + 48), 4103u);
}

TEST_P(LinuxFileNamespace, SyncFlagsBelongToTheOpenDescription) {
  const bool X64 = GetParam() == GuestArchitecture::X64;
  const unsigned Large = X64 ? 00100000 : 0400000;
  constexpr unsigned Data = 010000, Full = 04000000, Sync = Full | Data;
  Options.LinuxFiles->Devices["/dev/board"].OpenErrno = 19;
  Options.LinuxFiles->DynamicProc = LinuxProcOptions{"fixture", 12};
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  ASSERT_EQ(open("/files/data", 2 | Full), 3u);
  ASSERT_EQ(call(ServiceKind::Dup, 3), 4u);
  ASSERT_EQ(open("/files/data", 2 | Data), 5u);
  ASSERT_EQ(open("/files/data", 2), 6u);
  ASSERT_EQ(call(ServiceKind::Fcntl, 4, 4, 0), 0u);
  ASSERT_EQ(call(ServiceKind::Fcntl, 5, 4, Full), 0u);
  ASSERT_EQ(call(ServiceKind::Fcntl, 6, 4, Sync), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 3), 2 | Large | Sync);
  EXPECT_EQ(call(ServiceKind::Fcntl, 4, 3), 2 | Large | Sync);
  EXPECT_EQ(call(ServiceKind::Fcntl, 5, 3), 2 | Large | Data);
  EXPECT_EQ(call(ServiceKind::Fcntl, 6, 3), 2 | Large);
  ASSERT_EQ(open("/proc/self/fdinfo/3"), 7u);
  const std::string Info = std::string("pos:\t0\nflags:\t") +
                           (X64 ? "04110002" : "04410002") +
                           "\nmnt_id:\t1\nino:\t42\n";
  ASSERT_EQ(call(ServiceKind::Read, 7, Base + 512, 256), Info.size());
  EXPECT_EQ(bytes(Base + 512, Info.size()),
            std::vector<uint8_t>(Info.begin(), Info.end()));
  EXPECT_FALSE(openResult("/proc/self/fdinfo/3", Data));
  EXPECT_FALSE(openResult("/dev/board", Full));
}

TEST_P(LinuxFileNamespace, VectorSyncKeepsAppendAndOffsetRules) {
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android16_6_12;
  const auto FD = open("/files/data", 2 | 02000);
  const auto Flags = call(ServiceKind::Fcntl, FD, 3);
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 1, 0), 1u);
  llvm::cantFail(cpu().write(Base + 512, {'X', 'Y'}));
  vectors({{Base + 512, 1}, {Base + 513, 1}});
  ASSERT_EQ(call(ServiceKind::PWriteV2, FD, Base + 256, 2, UINT64_MAX, 0, 0x22),
            2u);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 3u);
  ASSERT_EQ(call(ServiceKind::PWriteV2, FD, Base + 256, 1, 0, 0, 0x14), 1u);
  EXPECT_EQ(call(ServiceKind::PWriteV2, FD, Base + 256, 1, 0, 0, 0x36),
            uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::PReadV2, FD, Base + 256, 1, INT64_MAX, 0, 6),
            uint64_t(-22));
  vectors({{Base + 1024, 4}});
  ASSERT_EQ(call(ServiceKind::PReadV2, FD, Base + 256, 1, 0, 0, 6), 4u);
  EXPECT_EQ(bytes(Base + 1024, 4), (std::vector<uint8_t>{'a', 'X', 'Y', 'X'}));
  EXPECT_EQ(call(ServiceKind::Fcntl, FD, 3), Flags);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 3u);
}

TEST_P(LinuxFileNamespace, OrdinaryOpenFlagsCheckOnlyTheLastSymlink) {
  const bool X64 = GetParam() == GuestArchitecture::X64;
  const unsigned Dir = X64 ? 00200000 : 040000;
  const unsigned NoFollow = X64 ? 00400000 : 0100000;
  const unsigned Large = X64 ? 00100000 : 0400000;
  constexpr unsigned Nonblock = 04000, NoCTTY = 0400;
  auto &F = *Options.LinuxFiles;
  F.SymbolicLinks["/files/link"] = {'n', 'o'};
  EXPECT_EQ(openResult("/files/link", NoFollow), uint64_t(-40));
  EXPECT_EQ(openResult("/files/link", NoFollow | Dir), uint64_t(-20));
  EXPECT_EQ(openResult("/files/link", NoFollow | 0300), uint64_t(-17));
  EXPECT_EQ(openResult("/files/link/", NoFollow | Dir), std::nullopt);
  EXPECT_EQ(openResult("/files/link/more", NoFollow), std::nullopt);
  EXPECT_EQ(openResult("/files/link", Nonblock), std::nullopt);
  EXPECT_EQ(openResult("/files/absent", Nonblock), uint64_t(-2));
  EXPECT_EQ(openResult("/files/data", Nonblock | Dir), uint64_t(-20));
  ASSERT_EQ(openResult("/files/data", NoFollow | Nonblock | NoCTTY), 3u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 3), NoFollow | Nonblock | Large);
  ASSERT_EQ(call(ServiceKind::Fcntl, 3, 4, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 3, 3), NoFollow | Large);
  ASSERT_EQ(openResult("/files", Nonblock | NoCTTY | Dir), 4u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 4, 3), Nonblock | Dir | Large);
}

TEST_P(LinuxFileNamespace, PathHandlesRespectTheLookupAndFlagContracts) {
  constexpr unsigned OPath = 010000000, Cloexec = 02000000;
  const bool X64 = GetParam() == GuestArchitecture::X64;
  const unsigned Directory = X64 ? 00200000 : 040000;
  const unsigned NoFollow = X64 ? 00400000 : 0100000;
  auto &F = *Options.LinuxFiles;
  F.SymbolicLinks["/files/link"] = {'d', 'a', 't', 'a'};
  auto &Device = F.Devices["/dev/board"];
  Device.OpenErrno = 19;
  EXPECT_EQ(openResult("/dev/board"), uint64_t(-19));
  ASSERT_EQ(openResult("/dev/board", OPath | 3), 3u);
  EXPECT_EQ(call(ServiceKind::Ioctl, 3, 0x541B, Base + 512), uint64_t(-9));
  EXPECT_EQ(openResult("/files/link", OPath | NoFollow | Directory),
            uint64_t(-20));
  EXPECT_EQ(openResult("/files/link/child", OPath | NoFollow), std::nullopt);
  ASSERT_EQ(openResult("/files/link", OPath | NoFollow), 4u);
  ASSERT_EQ(call(ServiceKind::Fcntl, 4, 1030, 9), 9u);
  ASSERT_EQ(call(ServiceKind::Close, 4), 0u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 9, 1), 1u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 9, 3), OPath | NoFollow);
  path("");
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, 9, Base, Base + 512, 2), 2u);
  EXPECT_EQ(bytes(Base + 512, 2), (std::vector<uint8_t>{'d', 'a'}));
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, 9, Base, Base + 512, 0),
            uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, 9, Base, 1, 4), uint64_t(-14));
  EXPECT_EQ(openResult("/files/data", OPath | Directory), uint64_t(-20));
  ASSERT_EQ(openResult("/files", OPath | Directory | Cloexec | 0100), 4u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 4, 3), OPath | Directory);
  path("./data");
  ASSERT_EQ(call(ServiceKind::OpenAt, 4, Base, OPath | 01002), 5u);
  EXPECT_EQ(call(ServiceKind::FaccessAt2, 4, Base, 0), 0u);
  EXPECT_EQ(call(ServiceKind::FaccessAt2, 5, Base, 0), uint64_t(-20));
  ASSERT_EQ(call(ServiceKind::OpenAt, 4, Base, 0), 6u);
  EXPECT_EQ(stat(5), stat(6));
  path("");
  ASSERT_EQ(call(ServiceKind::Statx, 5, Base, 0x1000, 0x7ff, Base + 1024), 0u);
  EXPECT_EQ(llvm::support::endian::read64le(bytes(Base + 1056, 8).data()), 42u);
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android16_6_12;
  EXPECT_EQ(call(ServiceKind::Fcntl, 5, 1027, 6), 0u);
  ASSERT_EQ(call(ServiceKind::Dup, 5), 7u);
  EXPECT_EQ(call(ServiceKind::Fcntl, 5, 1027, 7), 1u);
  Options.LinuxKernel->GKI = AndroidGKIKernel::Android15_6_6;
  EXPECT_EQ(call(ServiceKind::Fcntl, 5, 1027, 7), uint64_t(-9));
}

TEST_P(LinuxFileNamespace, PathHandlesCannotBecomeDataDescriptors) {
  constexpr unsigned OPath = 010000000;
  ASSERT_EQ(openResult("/files/data", OPath | 01003), 3u);
  ASSERT_EQ(openResult("/files", OPath), 4u);
  ASSERT_EQ(openResult("/files/data", 2), 5u);
  ASSERT_EQ(call(ServiceKind::EpollCreate1), 6u);
  const auto Initial = stat(5);
  for (uint32_t FD : {3u, 4u}) {
    SCOPED_TRACE(FD);
    for (auto K :
         {ServiceKind::Read, ServiceKind::Write, ServiceKind::ReadV,
          ServiceKind::WriteV, ServiceKind::PRead, ServiceKind::PWrite,
          ServiceKind::PReadV, ServiceKind::PWriteV, ServiceKind::Getdents64,
          ServiceKind::Ioctl, ServiceKind::FListXAttr})
      EXPECT_EQ(call(K, FD, 1, 1), uint64_t(-9));
    EXPECT_EQ(call(ServiceKind::Fcntl, FD, 4, 02000), uint64_t(-9));
    EXPECT_EQ(call(ServiceKind::Ftruncate, FD, 0), uint64_t(-9));
    EXPECT_EQ(call(ServiceKind::Fallocate, FD, 0, 0, 4096), uint64_t(-9));
    EXPECT_EQ(call(ServiceKind::CopyFileRange, FD, 0, 5, 0, 1), uint64_t(-9));
    EXPECT_EQ(call(ServiceKind::CopyFileRange, 5, 0, FD, 0, 1), uint64_t(-9));
    EXPECT_EQ(call(ServiceKind::Sendfile, FD, 5, 0, 1), uint64_t(-9));
    EXPECT_EQ(call(ServiceKind::Sendfile, 5, FD, 0, 1), uint64_t(-9));
    EXPECT_EQ(call(ServiceKind::Mmap, 0, 4096, 1, 2, FD), uint64_t(-9));
    EXPECT_EQ(call(ServiceKind::EpollCtl, 6, 1, FD, Base + 2048), uint64_t(-9));
    llvm::cantFail(cpu().writeInteger(Base + 512, FD | (uint64_t(5) << 32), 8));
    EXPECT_EQ(call(ServiceKind::Poll, Base + 512, 1, 0), 1u);
    EXPECT_EQ(llvm::support::endian::read16le(bytes(Base + 518, 2).data()),
              32u);
    for (unsigned J : {0, 8, 16})
      llvm::cantFail(cpu().writeInteger(Base + 512 + J, uint64_t(1) << FD, 8));
    llvm::cantFail(cpu().write(Base + 1280, std::vector<uint8_t>(16, 0)));
    EXPECT_EQ(call(ServiceKind::PSelect, 5, Base + 512, Base + 520, Base + 528,
                   Base + 1024 + 256),
              3u);
    for (unsigned J : {0, 8, 16})
      EXPECT_EQ(
          llvm::support::endian::read64le(bytes(Base + 512 + J, 8).data()),
          uint64_t(1) << FD);
  }
  EXPECT_EQ(stat(5), Initial);
  EXPECT_EQ(call(ServiceKind::Lseek, 5, 0, 1), 0u);
}

TEST_P(LinuxFileNamespace,
       PathHandlesTrackTheOriginalFileAfterRenameAndUnlink) {
  enableFileUnlink(Options);
  Options.LinuxFiles->DynamicProc = LinuxProcOptions{"fixture", 12};
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  ASSERT_EQ(openResult("/files/data", 010000000 | 02000000), 3u);
  ASSERT_EQ(openResult("/files/data", 2), 4u);
  path("/files/moved");
  auto Target = bytes(Base, 13);
  llvm::cantFail(cpu().write(Base + 256, Target));
  path("/files/data");
  ASSERT_EQ(call(ServiceKind::Rename, Base, Base + 256), 0u);
  ASSERT_EQ(call(ServiceKind::Ftruncate, 4, 2), 0u);
  EXPECT_EQ(stat(3), stat(4));
  ASSERT_EQ(call(ServiceKind::Unlink, Base + 256), 0u);
  EXPECT_EQ(stat(3), stat(4));
  EXPECT_EQ(openResult("/files/moved", 010000000), uint64_t(-2));
  path("/proc/self/fd/3");
  const std::string Name = "/files/moved (deleted)";
  ASSERT_EQ(call(ServiceKind::ReadlinkAt, uint64_t(-100), Base, Base + 512, 64),
            Name.size());
  EXPECT_EQ(bytes(Base + 512, Name.size()),
            (std::vector<uint8_t>(Name.begin(), Name.end())));
  ASSERT_EQ(openResult("/proc/self/fdinfo/3"), 5u);
  const std::string Info = "pos:\t0\nflags:\t012000000\nmnt_id:\t1\nino:\t42\n";
  ASSERT_EQ(call(ServiceKind::Read, 5, Base + 4096, 256), Info.size());
  EXPECT_EQ(bytes(Base + 4096, Info.size()),
            (std::vector<uint8_t>(Info.begin(), Info.end())));
}

TEST_P(LinuxFileNamespace, DirectoryFDQueriesShareTheOpenPathWalk) {
  auto &F = *Options.LinuxFiles;
  F.SymbolicLinks["/files/link"] = {'d', 'a', 't', 'a'};
  F.WorkingDirectory = "/empty";
  const auto Dir = open("/files");
  const auto File = open("/files/data");
  auto Copy = call(ServiceKind::Dup, Dir);
  ASSERT_TRUE(Copy);
  ASSERT_EQ(call(ServiceKind::Close, Dir), 0u);

  for (auto Name : {"data", "./data", "../files/data",
                    "../empty//../files/data", "../../../files/./data"}) {
    SCOPED_TRACE(Name);
    path(Name);
    EXPECT_EQ(call(ServiceKind::FaccessAt, *Copy, Base, 0), 0u);
    EXPECT_EQ(call(ServiceKind::FaccessAt2, *Copy, Base, 0, 0x200), 0u);
    ASSERT_EQ(call(ServiceKind::Statx, *Copy, Base, 0, 0x7ff, Base + 1024), 0u);
    EXPECT_EQ(llvm::support::endian::read64le(bytes(Base + 1056, 8).data()),
              42u);
    ASSERT_EQ(call(ServiceKind::FstatAt, *Copy, Base, Base + 1536, 0), 0u);
    EXPECT_EQ(call(ServiceKind::ReadlinkAt, *Copy, Base, Base + 512, 10),
              uint64_t(-22));
  }
  path("../files/./link");
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, *Copy, Base, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'d', 'a', 't'}));
  path("/files/data");
  EXPECT_EQ(call(ServiceKind::FaccessAt, Dir, Base, 0), 0u);
  EXPECT_EQ(call(ServiceKind::FstatAt, File, Base, Base + 1536, 0), 0u);
  path("/files/link");
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, Dir, Base, Base + 512, 8), 4u);
  path("");
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, *Copy, Base, Base + 512, 1),
            uint64_t(-2));
}

TEST_P(LinuxFileNamespace, AtLookupsPreserveTheFirstTraversalFailure) {
  auto &F = *Options.LinuxFiles;
  auto Denied = directorySnapshot();
  Denied.Mode = 0040700;
  Denied.UID = Denied.GID = 1001;
  F.DirectoryCreation.emplace().Parents["/private"] = Denied;
  F.Directories.push_back("/private");
  const auto Dir = open("/files");
  const auto File = open("/files/data");
  const std::vector<uint8_t> Initial(256, 0xac);
  llvm::cantFail(cpu().write(Base + 1024, Initial));
  auto Check = [&](uint64_t FD, const char *Name, int Error) {
    SCOPED_TRACE(Name);
    SCOPED_TRACE(FD);
    path(Name);
    const uint64_t Expected = uint64_t(-Error);
    EXPECT_EQ(call(ServiceKind::FaccessAt, FD, Base, 0), Expected);
    EXPECT_EQ(call(ServiceKind::FaccessAt2, FD, Base, 0, 0), Expected);
    EXPECT_EQ(call(ServiceKind::FstatAt, FD, Base, Base + 1024, 0), Expected);
    EXPECT_EQ(call(ServiceKind::Statx, FD, Base, 0, 0x7ff, Base + 1024),
              Expected);
    EXPECT_EQ(call(ServiceKind::ReadlinkAt, FD, Base, Base + 1024, 20),
              Expected);
    EXPECT_EQ(call(ServiceKind::MkdirAt, FD, Base, 0700), Expected);
    EXPECT_EQ(call(ServiceKind::UnlinkAt, FD, Base), Expected);
    EXPECT_EQ(bytes(Base + 1024, 256), Initial);
  };
  Check(999, "data", 9);
  Check(File, "../files/data", 20);
  Check(Dir, "data/../data", 20);
  Check(Dir, "data/.", 20);
  Check(Dir, "absent/../data", 2);
  Check(Dir, "../private/../files/data", 13);
  Check(Dir, "../private/.", 13);
  Check(Dir, "../absent/../private/.", 2);
  Check(999, "/files/data/../empty", 20);
}

TEST_P(LinuxFileNamespace, EmptyPathUsesTheObservedWorkingDirectory) {
  auto &F = *Options.LinuxFiles;
  F.WorkingDirectory = "/files";
  F.DirectoryCreation.emplace().Parents["/files"] = directorySnapshot();
  const uint64_t Cwd = uint64_t(-100);
  path("");
  EXPECT_EQ(call(ServiceKind::FaccessAt2, Cwd, Base, 0, 0x1000), 0u);
  EXPECT_EQ(call(ServiceKind::FaccessAt2, Cwd, Base, 0, 0), uint64_t(-2));
  ASSERT_EQ(call(ServiceKind::FstatAt, Cwd, Base, Base + 512, 0x1000), 0u);
  ASSERT_EQ(call(ServiceKind::Statx, Cwd, Base, 0x1000, 0x7ff, Base + 1024),
            0u);
  EXPECT_EQ(llvm::support::endian::read64le(bytes(Base + 1056, 8).data()), 91u);
  path(".");
  ASSERT_EQ(call(ServiceKind::FstatAt, Cwd, Base, Base + 1536, 0), 0u);
  const auto Size = GetParam() == GuestArchitecture::X64 ? 144u : 128u;
  EXPECT_EQ(bytes(Base + 1536, Size), bytes(Base + 512, Size));
}

TEST_P(LinuxFileNamespace, ParentWalkRetainsDirectoryFDAndFileIdentity) {
  ASSERT_EQ(openResult("/empty"), 3u);
  path("../files/data");
  ASSERT_EQ(call(ServiceKind::OpenAt, 3, Base), 4u);
  EXPECT_EQ(call(ServiceKind::Read, 4, Base + 512, 1), 1u);
  EXPECT_EQ(bytes(Base + 512, 1), (std::vector<uint8_t>{'a'}));
  ASSERT_EQ(openResult("/files/../files/data"), 5u);
  EXPECT_EQ(call(ServiceKind::Read, 5, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
  EXPECT_EQ(call(ServiceKind::Read, 4, Base + 512, 1), 1u);
  EXPECT_EQ(bytes(Base + 512, 1), (std::vector<uint8_t>{'b'}));
  path("../files/data");
  EXPECT_EQ(call(ServiceKind::OpenAt, 99, Base), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::OpenAt, 4, Base), uint64_t(-20));
  path("/../../files/data");
  EXPECT_EQ(call(ServiceKind::OpenAt, 99, Base), 6u);
  for (const char *Name : {"/files/.", "/files/.///", "/files/..", "/.."}) {
    SCOPED_TRACE(Name);
    ASSERT_EQ(openResult(Name), 7u);
    EXPECT_EQ(call(ServiceKind::Close, 7), 0u);
  }
}

TEST_P(LinuxFileNamespace, ParentWalkPreservesVisitedErrorsAndBoundaries) {
  Options.LinuxFiles->SymbolicLinks["/alias"] = {'/', 'f', 'i', 'l', 'e', 's'};
  for (const char *Name : {"/missing/../files/data", "/missing/.",
                           "/empty/../absent", "/files/./../data"}) {
    SCOPED_TRACE(Name);
    path(Name);
    auto Guard = bytes(Base, 8192);
    ASSERT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base), uint64_t(-2));
    EXPECT_EQ(bytes(Base, 8192), Guard);
  }
  for (const char *Name :
       {"/files/data/../data", "/files/data/.", "/files/../files/data/"})
    EXPECT_EQ(openResult(Name), uint64_t(-20));
  EXPECT_FALSE(openResult("/alias/../files/data"));
  EXPECT_NE(Report.Diagnostic.find("link traversal"), std::string::npos);
  ASSERT_EQ(openResult("/files/data"), 3u);
  EXPECT_FALSE(openResult("/proc/self/fd/3/../../files/data"));
  Options.LinuxFiles->DynamicProc.emplace();
  EXPECT_FALSE(openResult("/proc/self/unknown/../maps"));
  EXPECT_NE(Report.Diagnostic.find("proc entry"), std::string::npos);
  ASSERT_EQ(openResult("/proc/self/../self/maps"), 4u);
}

TEST_P(LinuxFileNamespace, GuestGroupsApplyAfterOwnerBitsToPathSearch) {
  auto &F = *Options.LinuxFiles;
  F.DynamicProc = LinuxProcOptions{"fixture", 12};
  F.Files["/private/data"] = {'x'};
  auto &M = F.DirectoryCreation.emplace().Parents["/private"];
  M = directorySnapshot();
  M.UID = 1001;
  M.GID = 70001;
  M.Mode = 0040010;
  for (const char *Name : {"/private/data", "/private/./data",
                           "/private/missing", "/private/../empty"}) {
    SCOPED_TRACE(Name);
    EXPECT_EQ(openResult(Name), uint64_t(-13));
  }
  path("/private/./data");
  EXPECT_EQ(call(ServiceKind::FaccessAt, uint64_t(-100), Base, 0),
            uint64_t(-13));
  EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
            uint64_t(-13));
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, uint64_t(-100), Base, Base + 512, 64),
            uint64_t(-13));
  EXPECT_EQ(call(ServiceKind::StatFS, Base, Base + 512), uint64_t(-13));
  EXPECT_EQ(call(ServiceKind::ListXAttr, Base), uint64_t(-13));
  F.DynamicProc->Groups = std::vector<uint32_t>{7, 70001};
  EXPECT_EQ(call(ServiceKind::FaccessAt, uint64_t(-100), Base, 0), 0u);
  EXPECT_EQ(openResult("/private/./data"), 3u);
  M.UID = 1000;
  EXPECT_EQ(openResult("/private/./data"), uint64_t(-13));
  M.UID = 1001;
  M.Mode = 0040001;
  EXPECT_EQ(openResult("/private/./data"), uint64_t(-13));
  F.DynamicProc->Groups->clear();
  EXPECT_EQ(openResult("/private/./data"), 4u);
}

TEST_P(LinuxFileNamespace, ParentWalkSearchStartsAtTheSuppliedDirectoryFD) {
  auto &F = *Options.LinuxFiles;
  F.Files["/private/child/data"] = {'x'};
  F.Directories.push_back("/private/child/deep");
  auto M = directorySnapshot();
  M.UID = M.GID = 1001;
  M.Mode = 0040700;
  F.DirectoryCreation.emplace().Parents["/private"] = M;
  F.WorkingDirectory = "/private/child";
  EXPECT_EQ(openResult("/private/child/deep"), uint64_t(-13));
  ASSERT_EQ(openResult("deep"), 3u);
  path("./data");
  EXPECT_EQ(call(ServiceKind::FaccessAt, uint64_t(-100), Base, 0), 0u);
  path("/private/child/data");
  EXPECT_EQ(call(ServiceKind::FaccessAt, uint64_t(-100), Base, 0),
            uint64_t(-13));
  path("../data");
  ASSERT_EQ(call(ServiceKind::OpenAt, 3, Base), 4u);
  EXPECT_EQ(call(ServiceKind::Read, 4, Base + 512, 1), 1u);
  EXPECT_EQ(bytes(Base + 512, 1), (std::vector<uint8_t>{'x'}));
  EXPECT_EQ(openResult("/private/child/deep/../data"), uint64_t(-13));
  EXPECT_EQ(openResult("/private/../files/data"), uint64_t(-13));
  path("../../child/data");
  EXPECT_EQ(call(ServiceKind::OpenAt, 3, Base), uint64_t(-13));
}

TEST_P(LinuxFileNamespace, ParentWalkPreservesExactCreationGrants) {
  enableFileCreation(Options, "/empty/new", 3);
  for (const char *Name : {"/missing/../empty/new", "/empty/new/."}) {
    path(Name);
    ASSERT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0x42, 0600),
              uint64_t(-2));
  }
  path("/files/../empty/new");
  ASSERT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0x42, 0600), 3u);
  llvm::cantFail(cpu().write(Base + 512, {'x', 'y', 'z'}));
  EXPECT_EQ(call(ServiceKind::Write, 3, Base + 512, 3), 3u);
  ASSERT_EQ(openResult("/empty/new"), 4u);
  EXPECT_EQ(call(ServiceKind::Read, 4, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'x', 'y', 'z'}));
}

TEST_P(LinuxFileNamespace, RelativeCreationDoesNotRevisitDirectoryFDAncestors) {
  auto &F = *Options.LinuxFiles;
  F.Directories.insert(F.Directories.end(),
                       {"/locked", "/locked/inner", "/locked/inner/anchor",
                        "/locked/inner/work", "/locked/inner/anchor/child"});
  auto Locked = directorySnapshot();
  Locked.Mode = 0040700;
  Locked.UID = Locked.GID = 1001;
  Locked.Size = 60;
  Locked.LinkCount = 3;
  auto &Parents = F.DirectoryCreation.emplace().Parents;
  Parents["/locked"] = Locked;
  auto Writable = directorySnapshot();
  Writable.Inode = 92;
  Parents["/locked/inner/work"] = Writable;
  Writable.Inode = 93;
  Parents["/locked/inner/anchor/child"] = Writable;
  auto &Reservations = F.FileCreations.emplace().Files;
  Reservations["/locked/inner/work/new"] = {3};
  Reservations["/locked/inner/anchor/child/new"] = {3};
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  F.WorkingDirectory = "/locked/inner";
  auto Valid = linux_model::validateFileOptions(F);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  EXPECT_EQ(openResult("/locked/inner/anchor"), uint64_t(-13));
  ASSERT_EQ(openResult("anchor"), 3u);
  path("/locked/inner/work/new");
  EXPECT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0x42, 0600),
            uint64_t(-13));
  for (const char *Name : {"../work/new", "child/new"}) {
    SCOPED_TRACE(Name);
    path(Name);
    auto FD = call(ServiceKind::OpenAt, 3, Base, 0x42, 0600);
    ASSERT_EQ(FD, 4u);
    llvm::cantFail(cpu().write(Base + 512, {'x', 'y', 'z'}));
    EXPECT_EQ(call(ServiceKind::Write, *FD, Base + 512, 3), 3u);
    EXPECT_EQ(call(ServiceKind::Close, *FD), 0u);
    EXPECT_EQ(call(ServiceKind::OpenAt, 3, Base), 4u);
    EXPECT_EQ(call(ServiceKind::Read, 4, Base + 1024, 3), 3u);
    EXPECT_EQ(bytes(Base + 1024, 3), (std::vector<uint8_t>{'x', 'y', 'z'}));
    EXPECT_EQ(call(ServiceKind::Close, 4), 0u);
  }
}

TEST_P(LinuxFileNamespace, InteriorDotAliasesRetainFileAndDescriptorIdentity) {
  ASSERT_EQ(openResult("/files/data"), 3u);
  ASSERT_EQ(call(ServiceKind::Fstat, 3, Base + 1024), 0u);
  const auto Stat =
      bytes(Base + 1024, GetParam() == GuestArchitecture::X64 ? 144 : 128);
  ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
  for (const char *Name :
       {"/./files/data", "/files/./data", "//.//files//.//.//data"}) {
    SCOPED_TRACE(Name);
    ASSERT_EQ(openResult(Name, 2), 3u);
    EXPECT_EQ(call(ServiceKind::Access, Base, 0), 0u);
    EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1536),
              0u);
    EXPECT_EQ(bytes(Base + 1536, Stat.size()), Stat);
    EXPECT_EQ(call(ServiceKind::Read, 3, Base + 512, 3), 3u);
    EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
    path("/./proc/self/./fd/3");
    EXPECT_EQ(
        call(ServiceKind::ReadlinkAt, uint64_t(-100), Base, Base + 512, 64),
        11u);
    EXPECT_EQ(bytes(Base + 512, 11),
              (std::vector<uint8_t>{'/', 'f', 'i', 'l', 'e', 's', '/', 'd', 'a',
                                    't', 'a'}));
    EXPECT_EQ(call(ServiceKind::Close, 3), 0u);
  }
  ASSERT_EQ(openResult("/files/./data", 2), 3u);
  llvm::cantFail(cpu().write(Base + 512, {'Z'}));
  EXPECT_EQ(call(ServiceKind::Write, 3, Base + 512, 1), 1u);
  ASSERT_EQ(openResult("/files/data"), 4u);
  EXPECT_EQ(call(ServiceKind::Read, 4, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'Z', 'b', 'c'}));
}

TEST_P(LinuxFileNamespace, InteriorDotAliasesPreservePathRefusalsAndFDs) {
  Options.LinuxFiles->SymbolicLinks["/alias"] = {'/', 'f', 'i', 'l', 'e', 's'};
  for (const char *Name : {"/./missing", "/empty/./missing"})
    EXPECT_EQ(openResult(Name), uint64_t(-2));
  for (const char *Name :
       {"/files/data/./child", "/./files/data/", "/files/./data////"})
    EXPECT_EQ(openResult(Name), uint64_t(-20));
  for (const char *Name : {"/alias/./data", "./files/data"}) {
    SCOPED_TRACE(Name);
    path(Name);
    auto Guard = bytes(Base, 8192);
    EXPECT_FALSE(call(ServiceKind::OpenAt, uint64_t(-100), Base));
    EXPECT_EQ(bytes(Base, 8192), Guard);
  }
  EXPECT_EQ(openResult("/./files/data"), 3u);
  EXPECT_EQ(openResult("/./empty/"), 4u);
  path("/files/./data");
  EXPECT_EQ(call(ServiceKind::OpenAt, 4, Base), 5u);
  path("./data");
  EXPECT_EQ(call(ServiceKind::OpenAt, 4, Base), uint64_t(-2));
}

TEST_P(LinuxFileNamespace, RewoundDirectoryFDsCanCreateRenameAndUnlink) {
  enableFileCreation(Options, "/empty/new", 3);
  Options.LinuxFiles->FileRenames->Parents.insert("/empty");
  Options.LinuxFiles->FileUnlinks->Parents.insert("/empty");
  auto Valid = linux_model::validateFileOptions(*Options.LinuxFiles);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  ASSERT_EQ(open("/empty"), 3u);
  ASSERT_EQ(call(ServiceKind::Dup, 3), 4u);
  ASSERT_EQ(open("/empty"), 5u);
  ASSERT_EQ(call(ServiceKind::Getdents64, 3, Base + 2048, 64), 48u);
  path("./new");
  EXPECT_FALSE(call(ServiceKind::OpenAt, 5, Base, 0x42, 0600));
  EXPECT_EQ(call(ServiceKind::FaccessAt, 4, Base), uint64_t(-2));
  ASSERT_EQ(call(ServiceKind::Lseek, 4, 0, 0), 0u);
  ASSERT_EQ(call(ServiceKind::OpenAt, 3, Base, 0x42, 0600), 6u);
  llvm::cantFail(cpu().write(Base + 512, {'x'}));
  ASSERT_EQ(call(ServiceKind::Write, 6, Base + 512, 1), 1u);
  const char Target[] = "../empty/moved";
  llvm::cantFail(cpu().write(
      Base + 128,
      llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(Target),
                              sizeof(Target))));
  EXPECT_EQ(call(ServiceKind::RenameAt, 6, Base, 99, Base + 128),
            uint64_t(-20));
  EXPECT_EQ(call(ServiceKind::RenameAt, 3, Base, 99, Base + 128), uint64_t(-9));
  ASSERT_EQ(call(ServiceKind::RenameAt, 4, Base, 5, Base + 128), 0u);
  EXPECT_EQ(call(ServiceKind::FaccessAt, 3, Base), uint64_t(-2));
  EXPECT_EQ(call(ServiceKind::FaccessAt, 4, Base + 128), 0u);
  ASSERT_EQ(call(ServiceKind::Lseek, 6, 0, 0), 0u);
  ASSERT_EQ(call(ServiceKind::Read, 6, Base + 513, 1), 1u);
  EXPECT_EQ(bytes(Base + 513, 1), (std::vector<uint8_t>{'x'}));
  ASSERT_EQ(call(ServiceKind::Close, 6), 0u);
  ASSERT_EQ(call(ServiceKind::Getdents64, 3, Base + 2048, 128), 80u);
  EXPECT_EQ(bytes(Base + 2048 + 48 + 19, 6),
            (std::vector<uint8_t>{'m', 'o', 'v', 'e', 'd', 0}));
  EXPECT_FALSE(call(ServiceKind::UnlinkAt, 5, Base + 128));
  ASSERT_EQ(call(ServiceKind::Lseek, 4, 0, 0), 0u);
  ASSERT_EQ(call(ServiceKind::UnlinkAt, 5, Base + 128), 0u);
  EXPECT_EQ(call(ServiceKind::Getdents64, 3, Base + 2048, 128), 48u);
  EXPECT_EQ(call(ServiceKind::FaccessAt, 4, Base + 128), uint64_t(-2));
}

TEST_P(LinuxFileNamespace, InteriorDotAliasesShareNamespaceMutationGrants) {
  enableFileCreation(Options, "/empty/new", 3);
  Options.LinuxFiles->FileRenames->Parents.insert("/empty");
  Options.LinuxFiles->FileUnlinks->Parents.insert("/empty");
  auto Valid = linux_model::validateFileOptions(*Options.LinuxFiles);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  path("/empty/new/.");
  auto Guard = bytes(Base, 8192);
  EXPECT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0x42, 0600),
            uint64_t(-2));
  EXPECT_EQ(bytes(Base, 8192), Guard);
  path("/./empty/./new");
  ASSERT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0x42, 0600), 3u);
  llvm::cantFail(cpu().write(Base + 512, {'x', 'y', 'z'}));
  EXPECT_EQ(call(ServiceKind::Write, 3, Base + 512, 3), 3u);
  EXPECT_EQ(call(ServiceKind::Close, 3), 0u);
  ASSERT_EQ(openResult("/empty/new"), 3u);
  EXPECT_EQ(call(ServiceKind::Read, 3, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'x', 'y', 'z'}));
  EXPECT_EQ(call(ServiceKind::Close, 3), 0u);
  const char Target[] = "/empty/./moved";
  llvm::cantFail(cpu().write(
      Base + 128,
      llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(Target),
                              sizeof(Target))));
  path("/./empty/new");
  EXPECT_EQ(call(ServiceKind::Rename, Base, Base + 128), 0u);
  EXPECT_EQ(openResult("/empty/./new"), uint64_t(-2));
  ASSERT_EQ(openResult("/empty/moved"), 3u);
  EXPECT_EQ(call(ServiceKind::Read, 3, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'x', 'y', 'z'}));
  EXPECT_EQ(call(ServiceKind::Close, 3), 0u);
  path("/./empty/./moved");
  EXPECT_EQ(call(ServiceKind::UnlinkAt, uint64_t(-100), Base), 0u);
  EXPECT_EQ(openResult("/empty/moved"), uint64_t(-2));
}

TEST_P(LinuxFileNamespace, FileCreationAfterRenameKeepsBothObjectIdentities) {
  enableFileCreation(Options, "/files/data", 3);
  Options.LinuxFiles->DynamicProc = LinuxProcOptions{"fixture", 12};
  auto Valid = linux_model::validateFileOptions(*Options.LinuxFiles);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  ASSERT_EQ(open("/files/data"), 3u);
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 512, 1), 1u);
  const char Backup[] = "/files/backup";
  llvm::cantFail(cpu().write(
      Base + 128,
      llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(Backup),
                              sizeof(Backup))));
  path("/files/data");
  ASSERT_EQ(call(ServiceKind::Rename, Base, Base + 128), 0u);
  ASSERT_EQ(call(ServiceKind::Fstat, 3, Base + 1024), 0u);
  const bool X64 = GetParam() == GuestArchitecture::X64;
  const unsigned StatSize = X64 ? 144 : 128;
  const auto OldStat = bytes(Base + 1024, StatSize);
  path("/files");
  ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1536, 0),
            0u);
  auto Parent = bytes(Base + 1536, StatSize);
  llvm::support::endian::write64le(Parent.data() + 48, 80);
  path("/files/data");
  const auto Guard = bytes(Base, 8192);
  ProcessServiceEvent Open{0,
                           X64 ? 257u : 56u,
                           {UINT64_MAX, Base,
                            0xabcdef0000000000ULL | 0100 | 01000 | 2,
                            0x1234567800000000ULL | 0666, 0, 0},
                           {}};
  ASSERT_EQ(llvm::cantFail(Kernel->handle(Open)), 4u);
  EXPECT_EQ(bytes(Base, 8192), Guard);
  ASSERT_EQ(call(ServiceKind::Fstat, 3, Base + 2048), 0u);
  EXPECT_EQ(bytes(Base + 2048, StatSize), OldStat);
  ASSERT_EQ(call(ServiceKind::Fstat, 4, Base + 2560), 0u);
  auto NewStat = bytes(Base + 2560, StatSize);
  const auto Inode = llvm::support::endian::read64le(NewStat.data() + 8);
  EXPECT_NE(Inode, 0u);
  EXPECT_NE(Inode, 42u);
  EXPECT_NE(Inode, 91u);
  EXPECT_NE(Inode, 92u);
  std::vector<uint8_t> Expected(StatSize, 0);
  auto Put32 = [&](unsigned At, uint32_t Value) {
    llvm::support::endian::write32le(Expected.data() + At, Value);
  };
  auto Put64 = [&](unsigned At, uint64_t Value) {
    llvm::support::endian::write64le(Expected.data() + At, Value);
  };
  Put64(0, 7);
  Put64(8, Inode);
  Put32(X64 ? 24 : 16, 0100644);
  if (X64)
    Put64(16, 1);
  else
    Put32(20, 1);
  Put32(X64 ? 28 : 24, 1000);
  Put32(X64 ? 32 : 28, 1234);
  Put64(56, 4096);
  for (unsigned At : {72u, 88u, 104u}) {
    Put64(At, 100);
    Put64(At + 8, 123);
  }
  EXPECT_EQ(NewStat, Expected);
  ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 3072, 0),
            0u);
  EXPECT_EQ(bytes(Base + 3072, StatSize), NewStat);
  path("/files");
  ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 3584, 0),
            0u);
  EXPECT_EQ(bytes(Base + 3584, StatSize), Parent);
  ASSERT_EQ(open("/files", X64 ? 0x10000 : 0x4000), 5u);
  auto Count = call(ServiceKind::Getdents64, 5, Base + 4096, 1024);
  ASSERT_TRUE(Count);
  ASSERT_LE(*Count, 1024u);
  const auto Entries = bytes(Base + 4096, *Count);
  std::map<std::string, uint64_t> Identities;
  for (size_t At = 0; At < Entries.size();) {
    const auto Size = llvm::support::endian::read16le(Entries.data() + At + 16);
    ASSERT_GE(Size, 24u);
    ASSERT_LE(At + Size, Entries.size());
    Identities.emplace(reinterpret_cast<const char *>(Entries.data() + At + 19),
                       llvm::support::endian::read64le(Entries.data() + At));
    At += Size;
  }
  EXPECT_EQ(Identities.size(), 4u);
  EXPECT_EQ(Identities.at("."), 91u);
  EXPECT_EQ(Identities.at("backup"), 42u);
  EXPECT_EQ(Identities.at("data"), Inode);
  ASSERT_EQ(call(ServiceKind::Close, 5), 0u);
  ASSERT_EQ(open("/proc/self/fdinfo/4"), 5u);
  const std::string Info =
      std::string("pos:\t0\nflags:\t") + (X64 ? "0100002" : "0400002") +
      "\nmnt_id:\t1\nino:\t" + std::to_string(Inode) + "\n";
  ASSERT_EQ(call(ServiceKind::Read, 5, Base + 4096, 256), Info.size());
  EXPECT_EQ(bytes(Base + 4096, Info.size()),
            (std::vector<uint8_t>(Info.begin(), Info.end())));
  ASSERT_EQ(call(ServiceKind::Close, 5), 0u);
  llvm::cantFail(cpu().write(Base + 512, std::vector<uint8_t>{'x', 'y', 'z'}));
  ASSERT_EQ(call(ServiceKind::Write, 4, Base + 512, 3), 3u);
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 768, 2), 2u);
  EXPECT_EQ(bytes(Base + 768, 2), (std::vector<uint8_t>{'b', 'c'}));
  ASSERT_EQ(call(ServiceKind::Lseek, 4, 0, 0), 0u);
  ASSERT_EQ(call(ServiceKind::Read, 4, Base + 768, 3), 3u);
  EXPECT_EQ(bytes(Base + 768, 3), (std::vector<uint8_t>{'x', 'y', 'z'}));
  ASSERT_EQ(call(ServiceKind::Fstat, 4, Base + 2560), 0u);
  Put64(48, 3);
  Put64(64, 8);
  EXPECT_EQ(bytes(Base + 2560, StatSize), Expected);
  const char Moved[] = "/files/new";
  llvm::cantFail(cpu().write(
      Base + 128,
      llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(Moved),
                              sizeof(Moved))));
  path("/files/data");
  ASSERT_EQ(call(ServiceKind::Rename, Base, Base + 128), 0u);
  path("/proc/self/fd/4");
  ASSERT_EQ(call(ServiceKind::ReadlinkAt, UINT64_MAX, Base, Base + 384, 128),
            sizeof(Moved) - 1);
  EXPECT_EQ(bytes(Base + 384, sizeof(Moved) - 1),
            (std::vector<uint8_t>(Moved, Moved + sizeof(Moved) - 1)));
  ASSERT_EQ(call(ServiceKind::Close, 4), 0u);
  ASSERT_EQ(call(ServiceKind::Unlink, Base + 128), 0u);
  EXPECT_EQ(call(ServiceKind::Access, Base + 128, 0), uint64_t(-2));
  path("/files/data");
  EXPECT_FALSE(call(ServiceKind::OpenAt, UINT64_MAX, Base, 0102, 0666));
  EXPECT_NE(Report.Diagnostic.find("already consumed"), std::string::npos);
  EXPECT_EQ(call(ServiceKind::Access, Base, 0), uint64_t(-2));
  ASSERT_EQ(open("/files/backup"), 4u);
  ASSERT_EQ(call(ServiceKind::Read, 4, Base + 768, 3), 3u);
  EXPECT_EQ(bytes(Base + 768, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
  ASSERT_EQ(call(ServiceKind::Fstat, 4, Base + 2048), 0u);
  EXPECT_EQ(bytes(Base + 2048, StatSize), OldStat);
}

TEST_P(LinuxFileNamespace, FileCreationRefusalsKeepNamesMetadataBytesAndGrant) {
  enableFileCreation(Options, "/empty/new", 3);
  const auto Initial = Options;
  for (unsigned Case = 0; Case != 10; ++Case) {
    SCOPED_TRACE(Case);
    Options = Initial;
    auto &F = *Options.LinuxFiles;
    if (Case == 0)
      F.FileCreations.reset();
    if (Case == 1)
      F.FileCreations->Files = {{"/empty/other", {3}}};
    if (Case == 2)
      F.DirectoryCreation->Parents.at("/empty").Mode = 0040555;
    if (Case == 3)
      Options.LinuxTime.reset();
    if (Case == 5) {
      F.DynamicProc = LinuxProcOptions{"fixture", 12};
      F.DynamicProc->Mappings.push_back(
          {Base, 4096, 0, 99, 7, false, "/empty/new"});
    }
    if (Case == 7)
      F.DescriptorLimit = 3;
    auto Valid = linux_model::validateFileOptions(F);
    ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
    Kernel = std::make_unique<linux_model::LinuxServices>(
        cpu(), Layout, Base + 8192, Options, Report);
    if (Case == 4) {
      ASSERT_EQ(open("/empty",
                     GetParam() == GuestArchitecture::X64 ? 0x10000 : 0x4000),
                3u);
      ASSERT_EQ(call(ServiceKind::Getdents64, 3, Base + 2048, 24), 24u);
    }
    path("/empty");
    ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
              0u);
    auto Parent =
        bytes(Base + 1024, GetParam() == GuestArchitecture::X64 ? 144 : 128);
    path(Case == 9 ? "/empty/new/" : "/empty/new");
    auto Guard = bytes(Base, 8192);
    unsigned Flags = 0102;
    if (Case == 8)
      Flags |= GetParam() == GuestArchitecture::X64 ? 0x4000 : 0x10000;
    auto Result = call(ServiceKind::OpenAt, UINT64_MAX, Base, Flags,
                       Case == 6 ? 04666 : 0666);
    if (Case == 2 || Case == 7)
      EXPECT_EQ(Result, uint64_t(Case == 2 ? -13 : -24));
    else
      EXPECT_FALSE(Result);
    EXPECT_EQ(bytes(Base, 8192), Guard);
    EXPECT_EQ(call(ServiceKind::Access, Base, 0), uint64_t(-2));
    path("/empty");
    ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1536, 0),
              0u);
    EXPECT_EQ(bytes(Base + 1536, Parent.size()), Parent);
    if (Case == 4)
      ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
    F.FileCreations = Initial.LinuxFiles->FileCreations;
    F.DirectoryCreation->Parents.at("/empty").Mode = directorySnapshot().Mode;
    F.DynamicProc.reset();
    F.DescriptorLimit = Initial.LinuxFiles->DescriptorLimit;
    Options.LinuxTime = Initial.LinuxTime;
    path("/empty/new");
    EXPECT_EQ(call(ServiceKind::OpenAt, UINT64_MAX, Base, 0102, 0666), 3u);
    EXPECT_EQ(call(ServiceKind::Close, 3), 0u);
  }
}

TEST_P(LinuxFileNamespace,
       FileCreationPermissionsAndByteLimitFollowTheNewObject) {
  enableFileCreation(Options, "/empty/new", 1);
  path("/empty/new");
  ASSERT_EQ(call(ServiceKind::OpenAt, UINT64_MAX, Base, 0102, 0400), 3u);
  llvm::cantFail(cpu().write(Base + 512, std::vector<uint8_t>{'x'}));
  ASSERT_EQ(call(ServiceKind::Write, 3, Base + 512, 1), 1u);
  auto Guard = bytes(Base, 8192);
  EXPECT_FALSE(call(ServiceKind::Write, 3, Base + 512, 1));
  EXPECT_EQ(bytes(Base, 8192), Guard);
  ASSERT_EQ(call(ServiceKind::Lseek, 3, 0, 0), 0u);
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 768, 1), 1u);
  EXPECT_EQ(bytes(Base + 768, 1), (std::vector<uint8_t>{'x'}));
  ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
  EXPECT_EQ(call(ServiceKind::OpenAt, UINT64_MAX, Base, 1, 0), uint64_t(-13));
  EXPECT_EQ(call(ServiceKind::OpenAt, UINT64_MAX, Base, 01000, 0),
            uint64_t(-13));
  ASSERT_EQ(call(ServiceKind::OpenAt, UINT64_MAX, Base, 0, 0), 3u);
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 768, 1), 1u);
  EXPECT_EQ(bytes(Base + 768, 1), (std::vector<uint8_t>{'x'}));
  path("/empty");
  ASSERT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
            0u);
  EXPECT_EQ(
      llvm::support::endian::read64le(bytes(Base + 1024, 128).data() + 48),
      60u);
}

TEST_P(LinuxFileNamespace, FileCreationCountsPreserveEveryLiveGeneration) {
  enableFileCreation(Options, "/files/data", 3);
  Options.LinuxFiles->FileCreations->Files.at("/files/data").Count = 2;
  Options.LinuxFiles->FileUnlinks->Limit = 2;
  auto Valid = linux_model::validateFileOptions(*Options.LinuxFiles);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  const unsigned StatSize = GetParam() == GuestArchitecture::X64 ? 144 : 128;
  auto move = [&](const char *Target) {
    path("/files/data");
    llvm::StringRef Name(Target);
    std::vector<uint8_t> Value(Name.begin(), Name.end());
    Value.push_back(0);
    llvm::cantFail(cpu().write(Base + 128, Value));
    return call(ServiceKind::Rename, Base, Base + 128);
  };
  auto create = [&](unsigned Mode) {
    path("/files/data");
    return call(ServiceKind::OpenAt, UINT64_MAX, Base, 0102, Mode);
  };
  ASSERT_EQ(open("/files/data"), 3u);
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 512, 1), 1u);
  ASSERT_EQ(move("/files/backup"), 0u);
  ASSERT_EQ(call(ServiceKind::Fstat, 3, Base + 1024), 0u);
  const auto Original = bytes(Base + 1024, StatSize);
  ASSERT_EQ(create(0666), 4u);
  llvm::cantFail(cpu().write(Base + 512, std::vector<uint8_t>{'o', 'n', 'e'}));
  ASSERT_EQ(call(ServiceKind::Write, 4, Base + 512, 3), 3u);
  ASSERT_EQ(call(ServiceKind::Lseek, 4, 1, 0), 1u);
  // Opening an existing object with O_CREAT cannot spend a future generation.
  ASSERT_EQ(create(0600), 5u);
  ASSERT_EQ(call(ServiceKind::Close, 5), 0u);
  ASSERT_EQ(move("/files/first"), 0u);
  ASSERT_EQ(call(ServiceKind::Fstat, 4, Base + 1536), 0u);
  const auto First = bytes(Base + 1536, StatSize);
  const auto FirstInode = llvm::support::endian::read64le(First.data() + 8);
  path("/files/data");
  auto Guard = bytes(Base, 8192);
  EXPECT_FALSE(call(ServiceKind::OpenAt, UINT64_MAX, Base, 0102, 04666));
  EXPECT_EQ(bytes(Base, 8192), Guard);
  ASSERT_EQ(create(0600), 5u);
  ASSERT_EQ(call(ServiceKind::Fstat, 5, Base + 2048), 0u);
  const auto Second = bytes(Base + 2048, StatSize);
  const auto SecondInode = llvm::support::endian::read64le(Second.data() + 8);
  EXPECT_NE(FirstInode, 42u);
  EXPECT_NE(SecondInode, 42u);
  EXPECT_NE(FirstInode, SecondInode);
  EXPECT_EQ(llvm::support::endian::read64le(Second.data() + 48), 0u);
  EXPECT_EQ(llvm::support::endian::read64le(Second.data() + 64), 0u);
  EXPECT_EQ(
      llvm::support::endian::read32le(
          Second.data() + (GetParam() == GuestArchitecture::X64 ? 24 : 16)),
      0100600u);
  ASSERT_EQ(call(ServiceKind::Fstat, 3, Base + 2560), 0u);
  EXPECT_EQ(bytes(Base + 2560, StatSize), Original);
  ASSERT_EQ(call(ServiceKind::Fstat, 4, Base + 3072), 0u);
  EXPECT_EQ(bytes(Base + 3072, StatSize), First);
  llvm::cantFail(cpu().write(Base + 512, std::vector<uint8_t>{'t', 'w', 'o'}));
  ASSERT_EQ(call(ServiceKind::Write, 5, Base + 512, 3), 3u);
  Guard = bytes(Base, 8192);
  EXPECT_FALSE(call(ServiceKind::Write, 5, Base + 512, 1));
  EXPECT_EQ(bytes(Base, 8192), Guard);
  ASSERT_EQ(call(ServiceKind::Read, 4, Base + 768, 2), 2u);
  EXPECT_EQ(bytes(Base + 768, 2), (std::vector<uint8_t>{'n', 'e'}));
  ASSERT_EQ(call(ServiceKind::Read, 3, Base + 768, 2), 2u);
  EXPECT_EQ(bytes(Base + 768, 2), (std::vector<uint8_t>{'b', 'c'}));
  ASSERT_EQ(call(ServiceKind::Lseek, 5, 0, 0), 0u);
  ASSERT_EQ(call(ServiceKind::Read, 5, Base + 768, 3), 3u);
  EXPECT_EQ(bytes(Base + 768, 3), (std::vector<uint8_t>{'t', 'w', 'o'}));
  path("/files");
  ASSERT_EQ(call(ServiceKind::FstatAt, UINT64_MAX, Base, Base + 3584, 0), 0u);
  EXPECT_EQ(
      llvm::support::endian::read64le(bytes(Base + 3584, StatSize).data() + 48),
      100u);
  ASSERT_EQ(call(ServiceKind::Close, 5), 0u);
  path("/files/data");
  ASSERT_EQ(call(ServiceKind::Unlink, Base), 0u);
  Guard = bytes(Base, 8192);
  EXPECT_FALSE(call(ServiceKind::OpenAt, UINT64_MAX, Base, 0102, 0666));
  EXPECT_NE(Report.Diagnostic.find("already consumed"), std::string::npos);
  EXPECT_EQ(bytes(Base, 8192), Guard);
  EXPECT_EQ(call(ServiceKind::Access, Base, 0), uint64_t(-2));
  ASSERT_EQ(call(ServiceKind::Fstat, 4, Base + 3072), 0u);
  EXPECT_EQ(bytes(Base + 3072, StatSize), First);
  ASSERT_EQ(call(ServiceKind::Close, 4), 0u);
  path("/files/first");
  ASSERT_EQ(call(ServiceKind::Unlink, Base), 0u);
  path("/files");
  ASSERT_EQ(call(ServiceKind::FstatAt, UINT64_MAX, Base, Base + 3584, 0), 0u);
  EXPECT_EQ(
      llvm::support::endian::read64le(bytes(Base + 3584, StatSize).data() + 48),
      60u);
  ASSERT_EQ(call(ServiceKind::Fstat, 3, Base + 2560), 0u);
  EXPECT_EQ(bytes(Base + 2560, StatSize), Original);
}

TEST_P(LinuxFileNamespace, FileCreationCountsRetainInodesThroughTheFinalSlot) {
  enableFileCreation(Options, "/empty/new", 0);
  auto &F = *Options.LinuxFiles;
  F.FileCreations->Files.at("/empty/new").Count =
      LinuxFileCreationOptions::MaxFiles;
  F.FileUnlinks->Parents.insert("/empty");
  F.FileUnlinks->Limit = LinuxFileCreationOptions::MaxFiles;
  auto Valid = linux_model::validateFileOptions(F);
  ASSERT_FALSE(bool(Valid)) << llvm::toString(std::move(Valid));
  std::set<uint64_t> Inodes{42, 91, 92};
  const unsigned StatSize = GetParam() == GuestArchitecture::X64 ? 144 : 128;
  for (unsigned I = 0; I != LinuxFileCreationOptions::MaxFiles; ++I) {
    SCOPED_TRACE(I);
    path("/empty/new");
    ASSERT_EQ(call(ServiceKind::OpenAt, UINT64_MAX, Base, 0102, 0666), 3u);
    ASSERT_EQ(call(ServiceKind::Fstat, 3, Base + 1024), 0u);
    const auto Stat = bytes(Base + 1024, StatSize);
    EXPECT_TRUE(
        Inodes.insert(llvm::support::endian::read64le(Stat.data() + 8)).second);
    EXPECT_EQ(llvm::support::endian::read64le(Stat.data() + 48), 0u);
    EXPECT_EQ(call(ServiceKind::Read, 3, Base + 512, 1), 0u);
    ASSERT_EQ(call(ServiceKind::Close, 3), 0u);
    ASSERT_EQ(call(ServiceKind::Unlink, Base), 0u);
    EXPECT_EQ(call(ServiceKind::Access, Base, 0), uint64_t(-2));
  }
  EXPECT_EQ(Inodes.size(), LinuxFileCreationOptions::MaxFiles + 3u);
  const auto Guard = bytes(Base, 8192);
  EXPECT_FALSE(call(ServiceKind::OpenAt, UINT64_MAX, Base, 0102, 0666));
  EXPECT_NE(Report.Diagnostic.find("already consumed"), std::string::npos);
  EXPECT_EQ(bytes(Base, 8192), Guard);
  path("/empty");
  ASSERT_EQ(call(ServiceKind::FstatAt, UINT64_MAX, Base, Base + 1536, 0), 0u);
  EXPECT_EQ(
      llvm::support::endian::read64le(bytes(Base + 1536, StatSize).data() + 48),
      40u);
}

TEST_P(LinuxFileNamespace, UnlinkErrorsPreserveNamespaceBytesAndOpenCursors) {
  auto fd = open("/files/data");
  ASSERT_EQ(fd, 3u);
  for (auto [text, error] : {std::pair{"/absent", 2},
                             {"", 2},
                             {"//absent///", 2},
                             {"/files/data/child", 20},
                             {"/files/data/", 20}}) {
    path(text);
    auto before = bytes(Base, 8192);
    ProcessServiceEvent raw{0,
                            GetParam() == GuestArchitecture::X64 ? 263u : 35u,
                            {UINT64_MAX, Base, 0xabcdef0000000000ULL, 0, 0, 0},
                            {}};
    EXPECT_EQ(llvm::cantFail(Kernel->handle(raw)), uint64_t(0) - error);
    EXPECT_EQ(bytes(Base, 8192), before);
    if (GetParam() == GuestArchitecture::X64) {
      raw.Number = 87;
      raw.Arguments = {Base, 0, 0, 0, 0, 0};
      EXPECT_EQ(llvm::cantFail(Kernel->handle(raw)), uint64_t(0) - error);
    }
  }
  llvm::cantFail(cpu().write(Base + 8191, std::vector<uint8_t>{0}));
  EXPECT_EQ(call(ServiceKind::Unlink, Base + 8191), uint64_t(-2));
  EXPECT_EQ(call(ServiceKind::Unlink, Base + 8192), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::Unlink, 0), uint64_t(-14));
  llvm::cantFail(cpu().write(Base, std::vector<uint8_t>(4096, 'x')));
  EXPECT_EQ(call(ServiceKind::Unlink, Base), uint64_t(-36));
  EXPECT_EQ(call(ServiceKind::Read, fd, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
  EXPECT_EQ(call(ServiceKind::Close, fd), 0u);
  EXPECT_EQ(open("/files/data"), 3u);
}
TEST_P(LinuxFileNamespace, UnlinkResolvesTheParentBeforeCheckingRemovalPolicy) {
  path("files/missing");
  EXPECT_EQ(call(ServiceKind::UnlinkAt, UINT64_MAX, Base), uint64_t(-9));
  path("/files/../missing");
  EXPECT_EQ(call(ServiceKind::UnlinkAt, UINT64_MAX, Base), uint64_t(-2));
  Options.LinuxFiles->SymbolicLinks["/link"] = {'/', 'x'};
  for (auto [text, flags] : {std::pair{"/files/data", 0u},
                             {"/empty", 0u},
                             {"/link", 0u},
                             {"/link/child", 0u},
                             {"/absent", 512u},
                             {"/absent", 0x80000000u}}) {
    Kernel = std::make_unique<linux_model::LinuxServices>(
        cpu(), Layout, Base + 8192, Options, Report);
    path(text);
    auto before = bytes(Base, 8192);
    EXPECT_FALSE(call(ServiceKind::UnlinkAt, UINT64_MAX, Base, flags));
    EXPECT_EQ(Report.Stop, ProcessStopReason::UnsupportedService);
    EXPECT_EQ(bytes(Base, 8192), before);
  }
  Options.LinuxFiles.reset();
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  path("/absent");
  EXPECT_FALSE(call(ServiceKind::Unlink, Base));
  EXPECT_NE(Report.Diagnostic.find("explicit linux_files"), std::string::npos);
}
TEST_P(LinuxFileNamespace, UnlinkSeesRuntimeCreatedDirectories) {
  Options.LinuxFiles->DirectoryCreation.emplace().Parents["/empty"] =
      directorySnapshot();
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  ASSERT_FALSE(bool(linux_model::validateFileOptions(*Options.LinuxFiles)));
  path("/empty/new");
  EXPECT_EQ(call(ServiceKind::MkdirAt, uint64_t(-100), Base, 0755), 0u);
  auto before = bytes(Base, 8192);
  EXPECT_FALSE(call(ServiceKind::UnlinkAt, UINT64_MAX, Base, 0));
  EXPECT_NE(Report.Diagnostic.find("existing or unresolved object"),
            std::string::npos);
  EXPECT_EQ(bytes(Base, 8192), before);
}

TEST_P(LinuxFileNamespace,
       CreatedDirectoriesShareInodesMetadataAndOpenCursors) {
  Options.LinuxFiles->DirectoryCreation.emplace().Parents["/empty"] =
      directorySnapshot();
  Options.LinuxTime.emplace().Clocks[0] = {100, 123};
  ASSERT_FALSE(bool(linux_model::validateFileOptions(*Options.LinuxFiles)));
  auto D = open("/empty");
  ASSERT_EQ(D, 3u);
  EXPECT_EQ(call(ServiceKind::Getdents64, D, Base + 512, 48), 48u);
  EXPECT_EQ(call(ServiceKind::Getdents64, D, Base + 512, 48), 0u);
  path("//empty//z///");
  ProcessServiceEvent Raw{0,
                          GetParam() == GuestArchitecture::X64 ? 258u : 34u,
                          {UINT64_MAX, Base, 0xabcdef0000001fffULL, 0, 0, 0},
                          {}};
  EXPECT_EQ(llvm::cantFail(Kernel->handle(Raw)), 0u);
  const auto Child = open("/empty/z");
  EXPECT_EQ(call(ServiceKind::Fstat, Child, Base + 1024), 0u);
  const unsigned Size = GetParam() == GuestArchitecture::X64 ? 144 : 128;
  auto S = bytes(Base + 1024, Size);
  auto Word = [&](unsigned Offset) {
    return llvm::support::endian::read64le(S.data() + Offset);
  };
  auto Int = [&](unsigned Offset) {
    return llvm::support::endian::read32le(S.data() + Offset);
  };
  const bool X64 = GetParam() == GuestArchitecture::X64;
  EXPECT_EQ(Word(0), 7u);
  const auto Inode = Word(8);
  EXPECT_NE(Inode, 91u);
  EXPECT_NE(Inode, 42u);
  EXPECT_NE(Inode, 0u);
  EXPECT_EQ(Int(X64 ? 24 : 16), 0043755u);
  EXPECT_EQ(Int(X64 ? 16 : 20), 2u);
  EXPECT_EQ(Int(X64 ? 28 : 24), 1000u);
  EXPECT_EQ(Int(X64 ? 32 : 28), 1234u);
  EXPECT_EQ(Word(48), 40u);
  EXPECT_EQ(Word(56), 4096u);
  EXPECT_EQ(Word(64), 0u);
  for (unsigned At : {72u, 88u, 104u}) {
    EXPECT_EQ(Word(At), 100u);
    EXPECT_EQ(Word(At + 8), 123u);
  }
  EXPECT_EQ(call(ServiceKind::Getdents64, D, Base + 512, 24), 24u);
  auto E = bytes(Base + 512, 24);
  EXPECT_EQ(llvm::support::endian::read64le(E.data()), Inode);
  EXPECT_EQ(E[18], 4);
  EXPECT_EQ(E[19], 'z');
  EXPECT_EQ(E[20], 0);
  EXPECT_EQ(call(ServiceKind::Getdents64, D, Base + 512, 48), 0u);
  // Insert a lexically earlier sibling after EOF. Existing cookies do not
  // repeat z or hide the new a; dup consumes the original description.
  ASSERT_TRUE(Kernel->clock().advanceTo(1000000007, Report));
  path("/empty/a");
  EXPECT_EQ(call(ServiceKind::MkdirAt, uint64_t(-100), Base, 0700), 0u);
  const auto Alias = call(ServiceKind::Dup, D);
  ASSERT_TRUE(Alias);
  EXPECT_EQ(call(ServiceKind::Getdents64, *Alias, Base + 512, 24), 24u);
  EXPECT_EQ(bytes(Base + 531, 2), (std::vector<uint8_t>{'a', 0}));
  EXPECT_EQ(call(ServiceKind::Getdents64, D, Base + 512, 48), 0u);
  EXPECT_EQ(call(ServiceKind::Fstat, D, Base + 1024), 0u);
  S = bytes(Base + 1024, Size);
  EXPECT_EQ(Word(8), 91u);
  EXPECT_EQ(Int(X64 ? 16 : 20), 4u);
  EXPECT_EQ(Word(48), 80u);
  EXPECT_EQ(Word(72), 3u); // noatime, including enumeration
  EXPECT_EQ(Word(80), 4u);
  EXPECT_EQ(Word(88), 101u);
  EXPECT_EQ(Word(96), 130u);
  const auto ParentAfter = S;
  EXPECT_EQ(call(ServiceKind::MkdirAt, 0, Base, 0), uint64_t(-17));
  EXPECT_EQ(call(ServiceKind::Fstat, D, Base + 1024), 0u);
  EXPECT_EQ(bytes(Base + 1024, Size), ParentAfter);
  EXPECT_EQ(call(ServiceKind::Close, Child), 0u);
  EXPECT_EQ(call(ServiceKind::Fstat, open("/empty/z"), Base + 1024), 0u);
  S = bytes(Base + 1024, Size);
  EXPECT_EQ(Word(8), Inode);
  path("/empty/z");
  EXPECT_EQ(call(ServiceKind::FstatAt, UINT64_MAX, Base, Base + 1280, 0), 0u);
  EXPECT_EQ(bytes(Base + 1280, Size), S);
  EXPECT_EQ(call(ServiceKind::Lseek, D, 0, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Getdents64, D, Base + 512, 96), 96u);
  EXPECT_EQ(bytes(Base + 579, 2), (std::vector<uint8_t>{'z', 0}));
  EXPECT_EQ(bytes(Base + 603, 2), (std::vector<uint8_t>{'a', 0}));
}
TEST_P(LinuxFileNamespace, DirectoryAdmissionIsAtomicForTimeCapacityAndMode) {
  auto &C = Options.LinuxFiles->DirectoryCreation.emplace();
  C.Parents["/empty"] = directorySnapshot();
  C.Limit = 1;
  path("/empty/new");
  EXPECT_FALSE(call(ServiceKind::MkdirAt, 0, Base, 0777));
  EXPECT_EQ(call(ServiceKind::FaccessAt, 0, Base, 0), uint64_t(-2));
  Options.LinuxTime.emplace().Clocks[0] = {100, 0};
  EXPECT_EQ(call(ServiceKind::MkdirAt, 0, Base, 0500), 0u);
  path("/empty/new/sub");
  EXPECT_EQ(call(ServiceKind::MkdirAt, 0, Base, 0777), uint64_t(-13));
  path("/empty/second");
  EXPECT_FALSE(call(ServiceKind::MkdirAt, 0, Base, 0777));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  EXPECT_EQ(call(ServiceKind::FaccessAt, 0, Base, 0), uint64_t(-2));
  path("/empty/new");
  EXPECT_EQ(call(ServiceKind::MkdirAt, 0, Base, 0777), uint64_t(-17));
}
TEST_P(LinuxFileNamespace, DirectoryModesUseCallerIdentityAndParentSetgid) {
  auto &C = Options.LinuxFiles->DirectoryCreation.emplace();
  auto M = directorySnapshot();
  M.Mode = 0040777;
  M.UID = 777;
  M.GID = 888;
  C.Parents["/empty"] = M;
  C.Umask = 0077;
  Options.LinuxTime.emplace().Clocks[0] = {100, 0};
  path("/empty/new");
  EXPECT_EQ(call(ServiceKind::MkdirAt, 0, Base, 07777), 0u);
  const auto F = open("/empty/new");
  EXPECT_EQ(call(ServiceKind::Fstat, F, Base + 512), 0u);
  const bool X64 = GetParam() == GuestArchitecture::X64;
  auto S = bytes(Base + 512, 144);
  auto Int = [&](unsigned Offset) {
    return llvm::support::endian::read32le(S.data() + Offset);
  };
  EXPECT_EQ(Int(X64 ? 24 : 16), 0041700u);
  EXPECT_EQ(Int(X64 ? 28 : 24), 1000u);
  EXPECT_EQ(Int(X64 ? 32 : 28), 1000u);
  path("/empty/new/nested");
  EXPECT_EQ(call(ServiceKind::MkdirAt, 0, Base, 0777), 0u);
  EXPECT_EQ(call(ServiceKind::Fstat, F, Base + 512), 0u);
  S = bytes(Base + 512, 144);
  EXPECT_EQ(Int(X64 ? 16 : 20), 3u);
}

TEST_P(LinuxFileNamespace, DirectoryMetadataRejectsInodeAndNamespaceConflicts) {
  auto &C = Options.LinuxFiles->DirectoryCreation.emplace();
  C.Parents["/empty"] = directorySnapshot();
  const auto Good = *Options.LinuxFiles;
  for (unsigned Mode = 0; Mode != 6; ++Mode) {
    *Options.LinuxFiles = Good;
    auto &D = *Options.LinuxFiles->DirectoryCreation;
    if (Mode == 0)
      D.Parents["/empty"].Inode = 42;
    if (Mode == 1)
      Options.LinuxFiles->Files["/empty/child"] = {};
    if (Mode == 2)
      Options.LinuxFiles->Directories.push_back("/empty/sub");
    if (Mode == 3)
      D.Parents["/empty"].AccessTime.Nanoseconds = 1000000000;
    if (Mode == 4)
      D.Parents["/empty"].Mode = 0100755;
    if (Mode == 5)
      D.Parents["/proc/self/fd"] = directorySnapshot();
    auto E = linux_model::validateFileOptions(*Options.LinuxFiles);
    EXPECT_TRUE(bool(E));
    llvm::consumeError(std::move(E));
  }
}

TEST_P(LinuxFileNamespace, WorkingDirectoryHasExactBytesAndKernelErrorOrder) {
  Options.LinuxFiles->WorkingDirectory = "/empty";
  EXPECT_EQ(call(ServiceKind::Getcwd, Base + 512, 7), 7u);
  EXPECT_EQ(bytes(Base + 512, 8),
            (std::vector<uint8_t>{'/', 'e', 'm', 'p', 't', 'y', 0, 0}));
  for (uint64_t Size : {0u, 1u, 6u})
    EXPECT_EQ(call(ServiceKind::Getcwd, UINT64_MAX, Size), uint64_t(-34));
  EXPECT_EQ(call(ServiceKind::Getcwd, UINT64_MAX, 7), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::Getcwd, Base + 1024, UINT64_MAX), 7u);
  EXPECT_EQ(bytes(Base + 1024, 7), bytes(Base + 512, 7));
  ProcessServiceEvent Raw{0,
                          GetParam() == GuestArchitecture::X64 ? 79u : 17u,
                          {Base + 1536, 7, 0, 0, 0, 0},
                          {}};
  EXPECT_EQ(llvm::cantFail(Kernel->handle(Raw)), 7u);
  EXPECT_EQ(bytes(Base + 1536, 7), bytes(Base + 512, 7));
  llvm::cantFail(
      cpu().addressSpace()->protect(Base + 4096, 4096, Read | UserAccessible));
  EXPECT_FALSE(call(ServiceKind::Getcwd, Base + 4093, 7));
  EXPECT_EQ(Report.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(bytes(Base + 4093, 3), (std::vector<uint8_t>{0, 0, 0}));
  Options.LinuxFiles->WorkingDirectory = "/";
  EXPECT_EQ(call(ServiceKind::Getcwd, Base + 512, 2), 2u);
  EXPECT_EQ(bytes(Base + 512, 2), (std::vector<uint8_t>{'/', 0}));
}

TEST_P(LinuxFileNamespace, WorkingDirectoryRequiresExplicitDirectoryIdentity) {
  EXPECT_FALSE(call(ServiceKind::Getcwd, Base + 512, 16));
  EXPECT_NE(Report.Diagnostic.find("not supplied"), std::string::npos);
  for (const char *Path : {"", "relative", "/missing", "/files/data", "/files",
                           "/empty/", "//empty", "/empty/.."}) {
    Options.LinuxFiles->WorkingDirectory = Path;
    auto E = linux_model::validateFileOptions(*Options.LinuxFiles);
    EXPECT_TRUE(bool(E)) << Path;
    llvm::consumeError(std::move(E));
  }
  Options.LinuxFiles->WorkingDirectory = "/empty";
  auto E = linux_model::validateFileOptions(*Options.LinuxFiles);
  EXPECT_FALSE(bool(E));
  llvm::consumeError(std::move(E));
}

TEST_P(LinuxFileNamespace,
       RepeatedSeparatorsShareFileBytesAndCapturedMetadata) {
  const auto Writer = open("///files////data", 2);
  ASSERT_EQ(Writer, 3u);
  for (const char *Name :
       {"/files/data", "//files/data", "/files//data", "////files/////data"}) {
    const auto Reader = open(Name);
    ASSERT_EQ(Reader, 4u);
    EXPECT_EQ(call(ServiceKind::Read, Reader, Base + 512, 3), 3u);
    EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
    EXPECT_EQ(call(ServiceKind::FaccessAt, uint64_t(-100), Base, 0), 0u);
    EXPECT_EQ(call(ServiceKind::FstatAt, uint64_t(-100), Base, Base + 1024, 0),
              0u);
    EXPECT_EQ(call(ServiceKind::Fstat, Reader, Base + 1280), 0u);
    const unsigned Size = GetParam() == GuestArchitecture::X64 ? 144 : 128;
    EXPECT_EQ(bytes(Base + 1024, Size), bytes(Base + 1280, Size));
    EXPECT_EQ(call(ServiceKind::Close, Reader), 0u);
  }
  llvm::cantFail(cpu().write(Base + 512, {'x', 'y'}));
  EXPECT_EQ(call(ServiceKind::Write, Writer, Base + 512, 2), 2u);
  const auto Reader = open("/files/data");
  EXPECT_EQ(call(ServiceKind::Read, Reader, Base + 512, 3), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'x', 'y', 'c'}));
  EXPECT_EQ(call(ServiceKind::Lseek, Writer, 0, 1), 2u);
}

TEST_P(LinuxFileNamespace, SeparatorAliasesRetainDirectoryAndLinkBoundaries) {
  EXPECT_EQ(open("/files//missing"), uint64_t(-2));
  EXPECT_EQ(open("///files//data////"), uint64_t(-20));
  EXPECT_EQ(open("//files//data//child"), uint64_t(-20));
  const auto Directory = open("///empty////");
  ASSERT_EQ(Directory, 3u);
  EXPECT_EQ(call(ServiceKind::Getdents64, Directory, Base + 512, 48), 48u);
  path("//files///data");
  EXPECT_EQ(call(ServiceKind::MkdirAt, uint64_t(-100), Base, 0777),
            uint64_t(-17));
  path("//missing///child");
  EXPECT_EQ(call(ServiceKind::MkdirAt, uint64_t(-100), Base, 0777),
            uint64_t(-2));
  const auto File = open("//files/data");
  ASSERT_EQ(File, 4u);
  path("///proc//self///fd//4");
  EXPECT_EQ(
      call(ServiceKind::ReadlinkAt, uint64_t(-100), Base, Base + 512, 128),
      11u);
  EXPECT_EQ(bytes(Base + 512, 11),
            (std::vector<uint8_t>{'/', 'f', 'i', 'l', 'e', 's', '/', 'd', 'a',
                                  't', 'a'}));
  path("//proc//self//fd//4///");
  EXPECT_FALSE(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0));
  EXPECT_EQ(Report.Stop, ProcessStopReason::UnsupportedService);
}

TEST_P(LinuxFileNamespace,
       SeparatorFoldingKeepsOriginalPathLengthAndUnknownDotWalks) {
  for (const char *Name : {"files//data"}) {
    path(Name);
    EXPECT_FALSE(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0));
  }
  std::string Long(4096, '/');
  path(Long.c_str());
  EXPECT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0), uint64_t(-36));
  // The input catalogue still has one canonical spelling per object.
  Options.LinuxFiles->Files["/files//other"] = {};
  auto Error = linux_model::validateFileOptions(*Options.LinuxFiles);
  EXPECT_TRUE(bool(Error));
  llvm::consumeError(std::move(Error));
}

TEST_P(LinuxFileNamespace, IoctlTraceKeepsEntryPointerAndRefusedCallBytes) {
  auto &D = Options.LinuxFiles->Devices["/dev/example"];
  D.AccessMode = 2;
  // The output overwrites the pointer cell. Observations still read the
  // originally selected destination, not a new address from output bytes.
  D.Ioctls = {{0x12345678,
               0,
               {},
               {{0, {}, {}, std::vector<uint8_t>(8, 0)},
                {0, 0, {0xa5, 0x5a}, {0x12, 0x34}}}}};
  auto &T = Options.LinuxFiles->IoctlTrace.emplace();
  T.Requests[0x12345678] = {{0, 8, {}}, {0, 2, 0}};
  llvm::cantFail(linux_model::validateFileOptions(*Options.LinuxFiles));
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  const auto FD = open("/dev/example", 2);
  llvm::cantFail(cpu().writeInteger(Base + 256, Base + 512, 8));
  llvm::cantFail(cpu().write(Base + 512, {0xa5, 0x5a}));
  ProcessServiceEvent E{0x1234,
                        GetParam() == GuestArchitecture::X64 ? 16u : 29u,
                        {FD | (uint64_t(7) << 32),
                         0x12345678 | (uint64_t(9) << 32), Base + 256, 0, 0, 0},
                        {}};
  ASSERT_EQ(llvm::cantFail(Kernel->handle(E)), 0u);
  ASSERT_EQ(Report.IoctlTrace.size(), 1u);
  const auto &C = Report.IoctlTrace[0];
  EXPECT_EQ(C.PC, 0x1234u);
  EXPECT_EQ(C.FD, FD);
  EXPECT_EQ(C.Request, 0x12345678u);
  EXPECT_FALSE(C.ReturnAddress);
  ASSERT_EQ(C.Memory.size(), 2u);
  EXPECT_EQ(C.Memory[1].Address, Base + 512);
  EXPECT_EQ(C.Memory[1].Before, (std::vector<uint8_t>{0xa5, 0x5a}));
  EXPECT_EQ(C.Memory[1].After, (std::vector<uint8_t>{0x12, 0x34}));
  EXPECT_EQ(C.Memory[0].After, std::vector<uint8_t>(8, 0));
  // A repeated transaction is unsupported, not turned into a trace success.
  const auto Before = bytes(Base, 8192);
  EXPECT_FALSE(llvm::cantFail(Kernel->handle(E)));
  EXPECT_EQ(Report.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(bytes(Base, 8192), Before);
  ASSERT_EQ(Report.IoctlTrace.size(), 2u);
  EXPECT_FALSE(Report.IoctlTrace[1].Result);
  EXPECT_EQ(Report.IoctlTrace[1].Memory[0].Before,
            Report.IoctlTrace[1].Memory[0].After);
}

TEST_P(LinuxFileNamespace,
       IoctlTraceSelectionPrecedesBudgetAndPreservesRefusals) {
  auto &D = Options.LinuxFiles->Devices["/dev/example"];
  D.AccessMode = 2;
  D.Ioctls = {{7, 0, {}, {}},
              {8, 37, {}, {{0, {}, {0xa5}, {0x7f}}}},
              {7, -13, {}, {}},
              {8, -22, {}, {}}};
  auto &T = Options.LinuxFiles->IoctlTrace.emplace();
  T.IncludeUnlisted = false;
  T.EventLimit = 1;
  T.ByteLimit = 2;
  T.Requests[8] = {{0, 1, {}}};
  llvm::cantFail(linux_model::validateFileOptions(*Options.LinuxFiles));
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  const auto FD = open("/dev/example", 2);
  llvm::cantFail(cpu().write(Base + 256, {0xa5}));
  EXPECT_EQ(call(ServiceKind::Ioctl, FD, 7, UINT64_MAX), 0u);
  EXPECT_TRUE(Report.IoctlTrace.empty());
  EXPECT_EQ(call(ServiceKind::Ioctl, FD, 8 | (uint64_t(9) << 32), Base + 256),
            37u);
  ASSERT_EQ(Report.IoctlTrace.size(), 1u);
  EXPECT_EQ(Report.IoctlTrace[0].Request, 8u);
  EXPECT_EQ(Report.IoctlTrace[0].Memory[0].Before,
            (std::vector<uint8_t>{0xa5}));
  EXPECT_EQ(Report.IoctlTrace[0].Memory[0].After, (std::vector<uint8_t>{0x7f}));
  EXPECT_EQ(call(ServiceKind::Ioctl, FD, 7, UINT64_MAX), uint64_t(-13));
  EXPECT_FALSE(Report.IoctlTraceTruncated);
  EXPECT_EQ(call(ServiceKind::Ioctl, FD, 8, Base + 256), uint64_t(-22));
  EXPECT_TRUE(Report.IoctlTraceTruncated);
  const auto Before = bytes(Base, 8192);
  EXPECT_FALSE(call(ServiceKind::Ioctl, FD, 7, UINT64_MAX));
  EXPECT_EQ(Report.Stop, ProcessStopReason::UnsupportedService);
  EXPECT_EQ(bytes(Base, 8192), Before);
  EXPECT_EQ(Report.IoctlTrace.size(), 1u);
}

TEST_P(LinuxFileNamespace,
       IoctlTraceEmptySelectionAndMetadataOnlyRequestsRemainDistinct) {
  for (bool Select : {false, true}) {
    SCOPED_TRACE(Select);
    Report = {ProcessProfile::LinuxELF64,
              GetParam(),
              ExecutionBackendKind::Unicorn,
              {}};
    auto &D = Options.LinuxFiles->Devices["/dev/example"];
    D.AccessMode = 2;
    D.Ioctls = {{7, 0, {}, {}}, {8, 1, {}, {}}};
    auto &T = Options.LinuxFiles->IoctlTrace.emplace();
    T.IncludeUnlisted = false;
    T.EventLimit = 1;
    T.ByteLimit = 1;
    if (Select)
      T.Requests[8] = {};
    Kernel = std::make_unique<linux_model::LinuxServices>(
        cpu(), Layout, Base + 8192, Options, Report);
    const auto FD = open("/dev/example", 2);
    EXPECT_EQ(call(ServiceKind::Ioctl, FD, 7, UINT64_MAX), 0u);
    EXPECT_EQ(call(ServiceKind::Ioctl, FD, 8, UINT64_MAX), 1u);
    EXPECT_FALSE(call(ServiceKind::Ioctl, FD, 9, UINT64_MAX));
    EXPECT_EQ(Report.Stop, ProcessStopReason::UnsupportedService);
    EXPECT_FALSE(Report.IoctlTraceTruncated);
    ASSERT_EQ(Report.IoctlTrace.size(), Select ? 1u : 0u);
    if (Select) {
      EXPECT_EQ(Report.IoctlTrace[0].Request, 8u);
      EXPECT_EQ(Report.IoctlTrace[0].Result, 1u);
      EXPECT_TRUE(Report.IoctlTrace[0].Memory.empty());
    }
  }
}

TEST_P(LinuxFileNamespace,
       DirentLayoutPaddingAndSeekCookiesAreIndependentOfHostABI) {
  auto FD = open("/empty");
  llvm::cantFail(cpu().write(Base + 256, std::vector<uint8_t>(64, 0xa5)));
  ASSERT_EQ(llvm::cantFail(Kernel->handle(
                {0,
                 GetParam() == GuestArchitecture::X64 ? 217u : 61u,
                 {FD, Base + 256, 48, 0, 0, 0},
                 {}})),
            48u);
  auto Actual = bytes(Base + 256, 64);
  std::vector<uint8_t> Expected(64, 0xa5);
  for (unsigned Offset : {0, 24}) {
    // Model-owned inode identities must be stable and distinct, but are not
    // captured native inode numbers. Check all other bytes independently.
    std::copy_n(Actual.begin() + Offset, 8, Expected.begin() + Offset);
    llvm::support::endian::write64le(Expected.data() + Offset + 8,
                                     Offset ? 2 : 1);
    Expected[Offset + 16] = 24;
    Expected[Offset + 17] = 0;
    Expected[Offset + 18] = 4;
    Expected[Offset + 19] = '.';
    if (Offset) {
      Expected[Offset + 20] = '.';
      Expected[Offset + 21] = 0;
    } else
      Expected[Offset + 20] = 0;
  }
  EXPECT_EQ(Actual, Expected);
  EXPECT_NE(llvm::support::endian::read64le(Actual.data()), 0u);
  EXPECT_NE(llvm::support::endian::read64le(Actual.data()),
            llvm::support::endian::read64le(Actual.data() + 24));
  EXPECT_EQ(call(ServiceKind::Getdents64, FD, UINT64_MAX, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Getdents64, FD, Base + 256, 0x80000000),
            uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 0u);
  ASSERT_EQ(call(ServiceKind::Getdents64, FD, Base + 256, 24), 24u);
  EXPECT_EQ(bytes(Base + 256, 24),
            std::vector<uint8_t>(Expected.begin(), Expected.begin() + 24));
}
TEST_P(LinuxFileNamespace,
       PartialWriteCommitsOnlyReadablePagesAndSharesObjectBytes) {
  const auto FD = open("/files/data", 2), Alias = *call(ServiceKind::Dup, FD),
             Reader = open("/files/data");
  llvm::cantFail(cpu().write(Base + 4092, {'W', 'X', 'Y', 'Z'}));
  llvm::cantFail(
      cpu().addressSpace()->protect(Base + 4096, 4096, UserAccessible));
  ASSERT_EQ(call(ServiceKind::Write, FD, Base + 4092, 8), 4u);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 4u);
  EXPECT_EQ(call(ServiceKind::Read, Reader, Base + 512, 8), 4u);
  EXPECT_EQ(bytes(Base + 512, 4), (std::vector<uint8_t>{'W', 'X', 'Y', 'Z'}));
  EXPECT_EQ(call(ServiceKind::Write, FD, Base + 4096, 1), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 4u);
  EXPECT_EQ(call(ServiceKind::Close, FD), 0u);
  EXPECT_EQ(call(ServiceKind::Write, Alias, Base + 4092, 1), 1u);
  EXPECT_FALSE(call(ServiceKind::Fstat, Reader, Base + 512));
  EXPECT_NE(Report.Diagnostic.find("invalidated"), std::string::npos);
}
TEST_P(LinuxFileNamespace, ProcCookiesSkipClosedSlotsAndEOFRequiresRewind) {
  const auto D = open("/proc/self/fd"), F = open("/files/data");
  ASSERT_EQ(D, 3u);
  ASSERT_EQ(F, 4u);
  EXPECT_EQ(call(ServiceKind::Close, 1), 0u);
  ASSERT_EQ(call(ServiceKind::Getdents64, D, Base + 256, 1024), 144u);
  auto B = bytes(Base + 256, 144);
  const uint64_t Cookies[] = {1, 2, 4, 5, 6, 258};
  const char *Names[] = {".", "..", "0", "2", "3", "4"};
  for (unsigned I = 0; I < 6; ++I) {
    EXPECT_EQ(llvm::support::endian::read64le(B.data() + 24 * I + 8),
              Cookies[I]);
    EXPECT_EQ(std::string(reinterpret_cast<char *>(B.data() + 24 * I + 19)),
              Names[I]);
  }
  llvm::cantFail(
      cpu().write(Base, {'/', 'p', 'r', 'o', 'c', '/', 's', 'e', 'l', 'f', 0}));
  llvm::cantFail(cpu().write(Base + 512, std::vector<uint8_t>(8, 0xa5)));
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, UINT64_MAX, Base, Base + 512, 8), 4u);
  EXPECT_EQ(bytes(Base + 512, 8),
            (std::vector<uint8_t>{'1', '0', '0', '0', 0xa5, 0xa5, 0xa5, 0xa5}));
  EXPECT_EQ(call(ServiceKind::Dup, F), 1u);
  EXPECT_EQ(call(ServiceKind::Getdents64, D, Base + 256, 1024), 0u);
  EXPECT_EQ(call(ServiceKind::Lseek, D, 3, 0), 3u);
  EXPECT_EQ(call(ServiceKind::Getdents64, D, Base + 256, 24), 24u);
  EXPECT_EQ(bytes(Base + 256 + 19, 2), (std::vector<uint8_t>{'1', 0}));
}
TEST_P(LinuxFileNamespace,
       BudgetRefusalAndExclusiveOpenDoNotTruncateOrAdvance) {
  const auto F = open("/files/data", 2);
  EXPECT_FALSE(
      call(ServiceKind::OpenAt, uint64_t(-100), Base,
           0100 | (GetParam() == GuestArchitecture::X64 ? 00200000 : 040000)));

  EXPECT_EQ(open("/files/data", 0100 | 0200 | 01000 | 1), uint64_t(-17));
  EXPECT_EQ(call(ServiceKind::Lseek, F, 8191, 0), 8191u);
  EXPECT_FALSE(call(ServiceKind::Write, F, Base, 2));
  EXPECT_EQ(call(ServiceKind::Lseek, F, 0, 1), 8191u);
  EXPECT_EQ(call(ServiceKind::Lseek, F, 0, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Read, F, Base + 512, 8), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
}
TEST_P(LinuxFileNamespace, AppendValidatesOriginalCursorBeforeSelectingEOF) {
  const auto F = open("/files/data", 1 | 02000),
             Alias = *call(ServiceKind::Dup, F), Reader = open("/files/data");
  ASSERT_EQ(call(ServiceKind::Lseek, F, INT64_MAX, 0), uint64_t(INT64_MAX));
  EXPECT_EQ(call(ServiceKind::Write, F, Base, 1), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), uint64_t(INT64_MAX));
  EXPECT_EQ(call(ServiceKind::Read, Reader, Base + 512, 8), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
  // Refusal leaves captured metadata valid and no bytes or cursor committed.
  EXPECT_EQ(call(ServiceKind::Fstat, Reader, Base + 512), 0u);
  EXPECT_EQ(call(ServiceKind::Write, F, UINT64_MAX, 1), uint64_t(-14));
  ASSERT_EQ(call(ServiceKind::Lseek, Alias, 100, 0), 100u);
  llvm::cantFail(cpu().write(Base + 256, {'Z'}));
  EXPECT_EQ(call(ServiceKind::Write, F, Base + 256, 1), 1u);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 4u);
  EXPECT_EQ(call(ServiceKind::Read, Reader, Base + 512, 8), 1u);
  EXPECT_EQ(bytes(Base + 512, 1), (std::vector<uint8_t>{'Z'}));
}
TEST_P(LinuxFileNamespace, PositionedIOCommitsOnlyAccessiblePrefixes) {
  const auto FD = open("/files/data", 2);
  const auto Alias = *call(ServiceKind::Dup, FD);
  ASSERT_EQ(call(ServiceKind::Lseek, Alias, 2, 0), 2u);
  llvm::cantFail(cpu().write(Base + 8190, {'P', 'Q'}));
  EXPECT_EQ(call(ServiceKind::PWrite, FD, Base + 8190, 4, 5), 2u);
  vectors({{Base + 8190, 2}, {Base + 8192, 3}});
  const auto Table = bytes(Base + 256, 32);
  EXPECT_EQ(call(ServiceKind::PWriteV, Alias, Base + 256, 2, 0, UINT64_MAX),
            2u);
  EXPECT_EQ(call(ServiceKind::PRead, FD, Base + 1024, 12, 0), 7u);
  EXPECT_EQ(bytes(Base + 1024, 7),
            (std::vector<uint8_t>{'P', 'Q', 'c', 0, 0, 'P', 'Q'}));
  EXPECT_EQ(call(ServiceKind::PReadV, FD, Base + 256, 2, 2), 2u);
  EXPECT_EQ(bytes(Base + 8190, 2), (std::vector<uint8_t>{'c', 0}));
  EXPECT_EQ(bytes(Base + 256, 32), Table);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 2u);
  EXPECT_EQ(call(ServiceKind::PReadV2, FD, Base + 256, 2, UINT64_MAX), 2u);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 4u);
  EXPECT_EQ(call(ServiceKind::PWriteV2, FD, Base + 256, 2, UINT64_MAX), 2u);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 6u);
}

TEST_P(LinuxFileNamespace, PositionedIOChecksOffsetProviderAndModeInOrder) {
  const auto ReadOnly = open("/files/data");
  const auto WriteOnly = open("/files/data", 1);
  const auto Dir = open("/empty");
  for (auto Kind : {ServiceKind::PRead, ServiceKind::PWrite,
                    ServiceKind::PReadV, ServiceKind::PWriteV}) {
    EXPECT_EQ(call(Kind, 99, UINT64_MAX, 1, UINT64_MAX), uint64_t(-22));
    EXPECT_EQ(call(Kind, 99, UINT64_MAX, 1, 0), uint64_t(-9));
    EXPECT_EQ(call(Kind, 1, UINT64_MAX, 1, 0), uint64_t(-29));
  }
  vectors({{Base + 512, 1}});
  EXPECT_EQ(call(ServiceKind::PReadV, Dir, Base + 256, 1), uint64_t(-21));
  EXPECT_EQ(call(ServiceKind::PReadV, Dir, UINT64_MAX, 0), 0u);
  EXPECT_EQ(call(ServiceKind::PWriteV, Dir, Base + 256, 1), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::PWrite, ReadOnly, UINT64_MAX, 1), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::PRead, WriteOnly, UINT64_MAX, 1), uint64_t(-9));
  for (auto K :
       {AndroidGKIKernel::Android15_6_6, AndroidGKIKernel::Android16_6_12}) {
    Options.LinuxKernel.emplace().GKI = K;
    auto Expected =
        K == AndroidGKIKernel::Android16_6_12 ? uint64_t(-9) : uint64_t(-14);
    EXPECT_EQ(call(ServiceKind::PReadV, WriteOnly, UINT64_MAX, 1), Expected);
    EXPECT_EQ(call(ServiceKind::PWriteV, ReadOnly, UINT64_MAX, 1), Expected);
    EXPECT_EQ(call(ServiceKind::PReadV, ReadOnly, UINT64_MAX, 0), 0u);
    EXPECT_EQ(call(ServiceKind::PWriteV, WriteOnly, UINT64_MAX, 0), 0u);
  }
}

TEST_P(LinuxFileNamespace, PositionedIORespectsBoundsAndV2Flags) {
  const auto FD = open("/files/data", 2);
  const auto Append = open("/files/data", 2 | 02000);
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 1, 0), 1u);
  const auto Before = stat(FD);
  vectors({{Base, 2}});
  EXPECT_EQ(call(ServiceKind::PReadV, FD, Base + 256, 1, INT64_MAX),
            uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::PWrite, Append, Base, 1, INT64_MAX),
            uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::PWriteV, Append, Base + 256, 1, INT64_MAX),
            uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::PReadV2, FD, Base + 256, 1, 0, UINT64_MAX,
                 uint64_t(1) << 32),
            2u);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 1u);
  EXPECT_FALSE(call(ServiceKind::PWriteV2, FD, Base + 256, 1, 0, 0, 1));
  EXPECT_NE(Report.Diagnostic.find("flags"), std::string::npos);
  EXPECT_FALSE(call(ServiceKind::PWriteV, FD, Base + 256, 1, 8191));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  EXPECT_EQ(stat(FD), Before);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 1u);
}

TEST_P(LinuxFileNamespace, AppendFlagsApplyOnlyToTheCurrentVector) {
  Options.LinuxKernel.emplace().GKI = AndroidGKIKernel::Android16_6_12;
  const auto FD = open("/files/data", 2), Alias = *call(ServiceKind::Dup, FD);
  const auto Append = open("/files/data", 2 | 02000);
  ASSERT_EQ(call(ServiceKind::Lseek, Alias, 1, 0), 1u);
  ASSERT_EQ(call(ServiceKind::Lseek, Append, 2, 0), 2u);
  llvm::cantFail(cpu().write(Base + 512, {'X', 'Y'}));
  vectors({{Base + 512, 1}, {Base + 513, 1}});
  EXPECT_EQ(call(ServiceKind::PWriteV2, FD, Base + 256, 2, 0, UINT64_MAX,
                 (uint64_t(1) << 32) | 0x10),
            2u);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 1u);
  EXPECT_EQ(call(ServiceKind::PWriteV2, Append, Base + 256, 1, 1, 0, 0x20), 1u);
  EXPECT_EQ(call(ServiceKind::Lseek, Append, 0, 1), 2u);
  EXPECT_EQ(
      call(ServiceKind::PWriteV2, Append, Base + 256, 2, UINT64_MAX, 0, 0x20),
      2u);
  EXPECT_EQ(call(ServiceKind::Lseek, Append, 0, 1), 4u);
  EXPECT_EQ(call(ServiceKind::PWrite, Append, Base + 513, 1, 0), 1u);
  EXPECT_EQ(call(ServiceKind::PWrite, Alias, Base + 513, 1, 0), 1u);
  vectors({{Base + 512, 1}, {Base + 8192, 1}});
  EXPECT_EQ(
      call(ServiceKind::PWriteV2, Alias, Base + 256, 2, UINT64_MAX, 0, 0x10),
      1u);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 7u);
  EXPECT_EQ(call(ServiceKind::Lseek, Append, 0, 1), 4u);
  vectors({{Base + 1024, 12}});
  EXPECT_EQ(call(ServiceKind::PReadV2, FD, Base + 256, 1, 0, 0, 0x10), 7u);
  EXPECT_EQ(bytes(Base + 1024, 7),
            (std::vector<uint8_t>{'Y', 'X', 'X', 'Y', 'Y', 'Y', 'X'}));
  EXPECT_EQ(
      call(ServiceKind::PReadV2, Append, Base + 256, 1, UINT64_MAX, 0, 0x20),
      3u);
  EXPECT_EQ(bytes(Base + 1024, 3), (std::vector<uint8_t>{'Y', 'Y', 'X'}));
  EXPECT_EQ(call(ServiceKind::Lseek, Append, 0, 1), 7u);
}

TEST_P(LinuxFileNamespace, NoAppendChecksFollowVectorAndRangeValidation) {
  const auto FD = open("/files/data", 2 | 02000);
  const auto Before = stat(FD);
  vectors({{Base + 512, 1}});
  EXPECT_FALSE(call(ServiceKind::PWriteV2, FD, Base + 256, 1, 0, 0, 0x20));
  EXPECT_NE(Report.Diagnostic.find("GKI"), std::string::npos);
  for (auto K :
       {AndroidGKIKernel::Android15_6_6, AndroidGKIKernel::Android16_6_12,
        AndroidGKIKernel::Android17_6_18}) {
    Options.LinuxKernel.emplace().GKI = K;
    const bool Old = K == AndroidGKIKernel::Android15_6_6;
    for (auto Kind : {ServiceKind::PReadV2, ServiceKind::PWriteV2}) {
      EXPECT_EQ(call(Kind, 99, UINT64_MAX, 1, uint64_t(-2), 0, 0x20),
                uint64_t(-22));
      EXPECT_EQ(call(Kind, 99, UINT64_MAX, 1, UINT64_MAX, 0, 0x20),
                uint64_t(-9));
      EXPECT_EQ(call(Kind, FD, UINT64_MAX, 1, 0, 0, 0x30), uint64_t(-14));
      EXPECT_EQ(call(Kind, FD, UINT64_MAX, 0, 0, 0, 0x30), 0u);
      EXPECT_EQ(call(Kind, FD, Base + 256, 1, INT64_MAX, 0, 0x30),
                uint64_t(-22));
      EXPECT_EQ(call(Kind, FD, Base + 256, 1, UINT64_MAX, 0, 0x30),
                uint64_t(Old ? -95 : -22));
      if (Old)
        EXPECT_EQ(call(Kind, FD, Base + 256, 1, 0, 0, 0x20), uint64_t(-95));
    }
  }
  EXPECT_EQ(stat(FD), Before);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 0u);
}

TEST_P(LinuxFileNamespace, VectoredWritesShareObjectBytesAndAppendCursors) {
  const auto FD = open("/files/data", 2), Alias = *call(ServiceKind::Dup, FD),
             Reader = open("/files/data"),
             Append = open("/files/data", 1 | 02000);
  llvm::cantFail(cpu().write(Base + 512, {0, 0xff, 'X', 'Y', 'Z'}));
  vectors({{Base + 512, 2}, {Base + 8192, 0}, {Base + 514, 3}});
  const auto Guard = bytes(Base + 256, 48);
  ASSERT_EQ(call(ServiceKind::Lseek, Alias, 5, 0), 5u);
  EXPECT_EQ(call(ServiceKind::WriteV, FD | (uint64_t(1) << 32), Base + 256,
                 (uint64_t(1) << 32) | 3),
            5u);
  EXPECT_EQ(bytes(Base + 256, 48), Guard);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 10u);
  ASSERT_EQ(call(ServiceKind::Lseek, Append, 100, 0), 100u);
  EXPECT_EQ(call(ServiceKind::WriteV, Append, Base + 256, 3), 5u);
  EXPECT_EQ(call(ServiceKind::Lseek, Append, 0, 1), 15u);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 10u);
  EXPECT_EQ(call(ServiceKind::Read, Reader, Base + 768, 32), 15u);
  EXPECT_EQ(bytes(Base + 768, 15),
            (std::vector<uint8_t>{'a', 'b', 'c', 0, 0, 0, 0xff, 'X', 'Y', 'Z',
                                  0, 0xff, 'X', 'Y', 'Z'}));
  EXPECT_FALSE(call(ServiceKind::Fstat, Reader, Base + 1024));
  EXPECT_NE(Report.Diagnostic.find("invalidated"), std::string::npos);
}

TEST_P(LinuxFileNamespace, FallocateTracksReservedPagesSeparatelyFromData) {
  trackWrites();
  const auto FD = open("/files/data", 2), Reader = open("/files/data");
  auto Check = [&](uint64_t Size, uint64_t Blocks) {
    auto S = stat(Reader);
    EXPECT_EQ(llvm::support::endian::read64le(S.data() + 48), Size);
    EXPECT_EQ(llvm::support::endian::read64le(S.data() + 64), Blocks);
    EXPECT_EQ(llvm::support::endian::read64le(S.data() + 72), 3u);
    for (unsigned Offset : {88u, 104u}) {
      EXPECT_EQ(llvm::support::endian::read64le(S.data() + Offset), 100u);
      EXPECT_EQ(llvm::support::endian::read64le(S.data() + Offset + 8), 123u);
    }
  };
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 13, 0), 13u);
  ASSERT_EQ(call(ServiceKind::Fallocate, FD, 1, 4096, 1), 0u);
  Check(3, 16);
  ASSERT_EQ(call(ServiceKind::Fallocate, FD, 1, 8191, 1), 0u);
  Check(3, 16);
  // A second request initialized the page, but it is still past EOF.
  ASSERT_EQ(call(ServiceKind::Fallocate, FD, 3, 0, 4096), 0u);
  Check(3, 8);
  EXPECT_EQ(call(ServiceKind::Lseek, Reader, 0, 3), uint64_t(-6));
  ASSERT_EQ(call(ServiceKind::Ftruncate, FD, 8192), 0u);
  Check(8192, 8);
  EXPECT_EQ(call(ServiceKind::Lseek, Reader, 0, 3), 4096u);
  ASSERT_EQ(call(ServiceKind::Fallocate, FD, 3, 4096, 4096), 0u);
  Check(8192, 0);
  ASSERT_EQ(call(ServiceKind::Fallocate, FD, 0, 1, 4096), 0u);
  Check(8192, 16);
  EXPECT_EQ(call(ServiceKind::Lseek, Reader, 0, 3), uint64_t(-6));
  llvm::cantFail(cpu().write(Base + 512, {'X', 'Y'}));
  ASSERT_EQ(call(ServiceKind::PWrite, FD, Base + 512, 2, 4095), 2u);
  Check(8192, 16);
  EXPECT_EQ(call(ServiceKind::Lseek, Reader, 0, 4), 8192u);
  ASSERT_EQ(call(ServiceKind::Fallocate, FD, 3, 4095, 1), 0u);
  Check(8192, 16);
  ASSERT_EQ(call(ServiceKind::PRead, Reader, Base + 512, 2, 4095), 2u);
  EXPECT_EQ(bytes(Base + 512, 2), (std::vector<uint8_t>{0, 'Y'}));
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 13u);

  // Truncating to the current size frees reservations past EOF.
  ASSERT_EQ(call(ServiceKind::Ftruncate, FD, 0), 0u);
  ASSERT_EQ(call(ServiceKind::Fallocate, FD, 1, 0, 8192), 0u);
  Check(0, 16);
  ASSERT_EQ(call(ServiceKind::Ftruncate, FD, 0), 0u);
  Check(0, 0);
}

TEST_P(LinuxFileNamespace, FallocateRejectsBeforeModifyingState) {
  trackWrites();
  const auto FD = open("/files/data", 2), Reader = open("/files/data");
  const auto Before = stat(FD);
  EXPECT_EQ(call(ServiceKind::Fallocate, 99, 0, -1, 0), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::Fallocate, Reader, 0, -1, 1), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Fallocate, Reader, 2, 0, 1), uint64_t(-95));
  EXPECT_EQ(call(ServiceKind::Fallocate, Reader, 3, 0, 1), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::Fallocate, FD, 0, 0, 0), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::Fallocate, FD, 0, INT64_MAX, 1), uint64_t(-27));
  for (unsigned Mode : {2u, 4u, 8u, 9u, 16u, 32u, 64u, 0x80000000u})
    EXPECT_EQ(call(ServiceKind::Fallocate, FD, Mode, 0, 1), uint64_t(-95));
  EXPECT_FALSE(call(ServiceKind::Fallocate, FD, 1, 8192, 1));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  Options.LinuxTime.reset();
  EXPECT_FALSE(call(ServiceKind::Fallocate, FD, 3, 0, 3));
  EXPECT_NE(Report.Diagnostic.find("clock"), std::string::npos);
  EXPECT_EQ(stat(FD), Before);
  ASSERT_EQ(call(ServiceKind::PRead, Reader, Base + 512, 3, 0), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
}

TEST_P(LinuxFileNamespace, SyncPreservesFileStateAndOrdersDescriptorErrors) {
  trackWrites();
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  const auto FD = open("/files/data", 2);
  ASSERT_EQ(FD, 3u);
  const auto Alias = *call(ServiceKind::Dup, FD);
  const auto Reader = open("/files/data");
  const auto Dir = open("/empty");
  const auto Path = open("/files/data", linux_model::OpenPathOnly);
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 4096, 0), 4096u);
  path("xyz");
  ASSERT_EQ(call(ServiceKind::Write, Alias, Base, 3), 3u);
  const auto Before = stat(FD);
  for (ServiceKind Kind : {ServiceKind::Fsync, ServiceKind::Fdatasync,
                           ServiceKind::SyncFS, ServiceKind::SyncFileRange}) {
    EXPECT_EQ(call(Kind, uint64_t(-1), -1, -1, 8), uint64_t(-9));
    EXPECT_EQ(call(Kind, Path, -1, -1, 8), uint64_t(-9));
    EXPECT_EQ(call(Kind, Alias | (1ULL << 32), 0, 0, 7), 0u);
    EXPECT_EQ(call(Kind, Reader, 1234, 0, 7), 0u);
    EXPECT_EQ(call(Kind, Dir, 0, 1, 0), 0u);
  }
  for (unsigned Flags = 0; Flags <= 7; ++Flags) {
    EXPECT_EQ(call(ServiceKind::SyncFileRange, FD, INT64_MAX, 0, Flags), 0u);
    EXPECT_EQ(call(ServiceKind::SyncFileRange, FD, 1, INT64_MAX - 1,
                   Flags | (1ULL << 32)),
              0u);
  }
  EXPECT_EQ(call(ServiceKind::SyncFileRange, FD, 1, INT64_MAX), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::SyncFileRange, FD, -1, 2), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::SyncFileRange, FD, 2, -1), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::SyncFileRange, FD, 0, 0, 8), uint64_t(-22));
  EXPECT_EQ(stat(Alias), Before);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 4099u);
  EXPECT_EQ(call(ServiceKind::Lseek, Reader, 0, 1), 0u);
  EXPECT_EQ(call(ServiceKind::PRead, Reader, Base + 64, 3, 4096), 3u);
  EXPECT_EQ(bytes(Base + 64, 3), (std::vector<uint8_t>{'x', 'y', 'z'}));
}

TEST_P(LinuxFileNamespace, SyncDistinguishesProcAndEventDescriptors) {
  Options.LinuxFiles->DynamicProc = LinuxProcOptions{"fixture", 12};
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  const auto Dir = open("/proc");
  const auto Maps = open("/proc/self/maps");
  ASSERT_EQ(Dir, 3u);
  ASSERT_EQ(Maps, 4u);
  const auto Event = *call(ServiceKind::EventFD2, 1, 0);
  const auto Poll = *call(ServiceKind::EpollCreate1);
  for (auto FD : {Dir, Maps, Event, Poll}) {
    EXPECT_EQ(call(ServiceKind::Fsync, FD), uint64_t(-22));
    EXPECT_EQ(call(ServiceKind::Fdatasync, FD), uint64_t(-22));
    EXPECT_EQ(call(ServiceKind::SyncFS, FD), 0u);
    EXPECT_EQ(call(ServiceKind::SyncFileRange, FD, 0, 0, 8), uint64_t(-22));
    EXPECT_EQ(call(ServiceKind::SyncFileRange, FD, 0, 0, 3),
              FD == Dir || FD == Maps ? 0u : uint64_t(-29));
  }
  ASSERT_EQ(call(ServiceKind::Read, Event, Base, 8), 8u);
  EXPECT_EQ(bytes(Base, 8), (std::vector<uint8_t>{1, 0, 0, 0, 0, 0, 0, 0}));
}

TEST_P(LinuxFileNamespace, TruncateSharesSparseExtentsAndWriteMetadata) {
  trackWrites();
  const auto FD = open("/files/data", 2), Reader = open("/files/data");
  auto Expected = stat(Reader);
  auto Check = [&](uint64_t Size, uint64_t Blocks, uint64_t Seconds) {
    llvm::support::endian::write64le(Expected.data() + 48, Size);
    llvm::support::endian::write64le(Expected.data() + 64, Blocks);
    for (unsigned Offset : {88u, 104u}) {
      llvm::support::endian::write64le(Expected.data() + Offset, Seconds);
      llvm::support::endian::write64le(Expected.data() + Offset + 8, 123);
    }
    EXPECT_EQ(stat(Reader), Expected);
  };
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 8189, 0), 8189u);
  ASSERT_EQ(call(ServiceKind::Truncate, Base, 8192), 0u);
  Check(8192, 8, 100);
  llvm::cantFail(cpu().write(Base + 512, {'Z'}));
  ASSERT_EQ(call(ServiceKind::PWrite, FD, Base + 512, 1, 4096), 1u);
  Check(8192, 16, 100);
  ASSERT_EQ(call(ServiceKind::Ftruncate, FD, 4097), 0u);
  Check(4097, 16, 100);
  ASSERT_EQ(call(ServiceKind::Ftruncate, FD, 4096), 0u);
  Check(4096, 8, 100);
  Options.LinuxTime->Clocks[0] = {101, 123};
  ASSERT_EQ(call(ServiceKind::Truncate, Base, 4096), 0u);
  Check(4096, 8, 101);
  ASSERT_EQ(call(ServiceKind::Ftruncate, FD, 8192), 0u);
  ASSERT_EQ(call(ServiceKind::PRead, Reader, Base + 512, 1, 4096), 1u);
  EXPECT_EQ(bytes(Base + 512, 1), (std::vector<uint8_t>{0}));
  Check(8192, 8, 101);
  ASSERT_EQ(call(ServiceKind::Truncate, Base, 0), 0u);
  Check(0, 0, 101);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 8189u);
}

TEST_P(LinuxFileNamespace, TruncateRefusalsLeaveTheInodeAndCursorIntact) {
  trackWrites();
  const auto FD = open("/files/data", 2);
  const auto Before = stat(FD);
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 1, 0), 1u);
  EXPECT_FALSE(call(ServiceKind::Truncate, Base, 8193));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  EXPECT_FALSE(call(ServiceKind::Ftruncate, FD, UINT64_C(1) << 32));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  Options.LinuxTime.reset();
  EXPECT_FALSE(call(ServiceKind::Ftruncate, FD, 0));
  EXPECT_NE(Report.Diagnostic.find("clock"), std::string::npos);
  EXPECT_EQ(stat(FD), Before);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 1u);
  ASSERT_EQ(call(ServiceKind::PRead, FD, Base + 512, 3, 0), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
}

TEST_P(LinuxFileNamespace, TruncateRequiresAnExplicitReservation) {
  Options.LinuxFiles->WriteLimits.clear();
  const auto FD = open("/files/data");
  const auto Before = stat(FD);
  EXPECT_FALSE(call(ServiceKind::Truncate, Base, 0));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  EXPECT_EQ(call(ServiceKind::Ftruncate, FD, 0), uint64_t(-22));
  EXPECT_EQ(stat(FD), Before);
}

TEST_P(LinuxFileNamespace, TruncateSeparatesARenamedFileFromItsReplacement) {
  enableFileCreation(Options, "/files/data", 8);
  llvm::cantFail(linux_model::validateFileOptions(*Options.LinuxFiles));
  const auto Old = open("/files/data", 2);
  const char Backup[] = "/files/backup";
  llvm::cantFail(cpu().write(
      Base + 128,
      llvm::ArrayRef<uint8_t>(reinterpret_cast<const uint8_t *>(Backup),
                              sizeof(Backup))));
  ASSERT_EQ(call(ServiceKind::Rename, Base, Base + 128), 0u);
  EXPECT_EQ(call(ServiceKind::Truncate, Base, 0), uint64_t(-2));
  ASSERT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base, 0102, 0400), 4u);
  EXPECT_EQ(call(ServiceKind::Truncate, Base, 1), uint64_t(-13));
  // Creation already granted write access to this open description.
  ASSERT_EQ(call(ServiceKind::Ftruncate, 4, 7), 0u);
  ASSERT_EQ(call(ServiceKind::Ftruncate, Old, 2), 0u);
  ASSERT_EQ(call(ServiceKind::Read, Old, Base + 512, 8), 2u);
  EXPECT_EQ(bytes(Base + 512, 2), (std::vector<uint8_t>{'a', 'b'}));
  ASSERT_EQ(call(ServiceKind::Read, 4, Base + 512, 8), 7u);
  EXPECT_EQ(bytes(Base + 512, 7), (std::vector<uint8_t>(7, 0)));
}

TEST_P(LinuxFileNamespace, UnlinkPreservesTheLastNameAndActualOpenInode) {
  enableFileCreation(Options, "/files/moved", 8);
  auto &F = *Options.LinuxFiles;
  F.DynamicProc = LinuxProcOptions{"fixture", 12};
  // Give a different file the exact name displayed for the removed one.
  const std::string Display = "/files/moved (deleted)";
  F.Files[Display] = {'d', 'e', 'f'};
  auto &Other = F.Metadata[Display];
  Other = F.Metadata.at("/files/data");
  Other.Inode = 105;
  F.DirectoryCreation->Parents.at("/files").Size = 80;
  llvm::cantFail(linux_model::validateFileOptions(F));
  Kernel = std::make_unique<linux_model::LinuxServices>(
      cpu(), Layout, Base + 8192, Options, Report);
  const auto Original = open("/files/data", 2);
  ASSERT_EQ(Original, 3u);
  ASSERT_EQ(call(ServiceKind::Dup, Original), 4u);
  ASSERT_EQ(call(ServiceKind::Read, Original, Base + 512, 1), 1u);
  const char Name[] = "/files/moved";
  llvm::cantFail(cpu().write(
      Base + 128, llvm::ArrayRef<uint8_t>(
                      reinterpret_cast<const uint8_t *>(Name), sizeof(Name))));
  ASSERT_EQ(call(ServiceKind::Rename, Base, Base + 128), 0u);
  auto Expected = stat(Original);
  ASSERT_EQ(call(ServiceKind::Close, Original), 0u);
  Options.LinuxTime->Clocks[0] = {101, 321};
  ASSERT_EQ(call(ServiceKind::UnlinkAt, uint64_t(-100), Base + 128, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Truncate, Base + 128, 0), uint64_t(-2));
  if (GetParam() == GuestArchitecture::X64)
    llvm::support::endian::write64le(Expected.data() + 16, 0);
  else
    llvm::support::endian::write32le(Expected.data() + 20, 0);
  llvm::support::endian::write64le(Expected.data() + 104, 101);
  llvm::support::endian::write64le(Expected.data() + 112, 321);
  EXPECT_EQ(stat(4), Expected);

  ASSERT_EQ(call(ServiceKind::OpenAt, uint64_t(-100), Base + 128, 0102, 0600),
            3u);
  const auto NewInode = llvm::support::endian::read64le(stat(3).data() + 8);
  EXPECT_NE(NewInode, 42u);
  EXPECT_NE(NewInode, 105u);
  path("/proc/self/fd/4");
  ASSERT_EQ(call(ServiceKind::ReadlinkAt, UINT64_MAX, Base, Base + 512, 128),
            Display.size());
  EXPECT_EQ(bytes(Base + 512, Display.size()),
            (std::vector<uint8_t>(Display.begin(), Display.end())));
  ASSERT_EQ(open("/proc/self/fdinfo/4"), 5u);
  const bool X64 = GetParam() == GuestArchitecture::X64;
  const std::string Info = std::string("pos:\t1\nflags:\t") +
                           (X64 ? "0100002" : "0400002") +
                           "\nmnt_id:\t1\nino:\t42\n";
  ASSERT_EQ(call(ServiceKind::Read, 5, Base + 4096, 256), Info.size());
  EXPECT_EQ(bytes(Base + 4096, Info.size()),
            (std::vector<uint8_t>(Info.begin(), Info.end())));
  ASSERT_EQ(call(ServiceKind::Ftruncate, 4, 2), 0u);
  ASSERT_EQ(call(ServiceKind::Read, 4, Base + 512, 8), 1u);
  EXPECT_EQ(bytes(Base + 512, 1), (std::vector<uint8_t>{'b'}));
  EXPECT_EQ(call(ServiceKind::Read, 3, Base + 512, 8), 0u);
  ASSERT_EQ(call(ServiceKind::Close, 4), 0u);
  path("/proc/self/fd/4");
  EXPECT_EQ(call(ServiceKind::ReadlinkAt, UINT64_MAX, Base, Base + 512, 128),
            uint64_t(-2));
  ASSERT_EQ(open(Display.c_str()), 4u);
  EXPECT_EQ(llvm::support::endian::read64le(stat(4).data() + 8), 105u);
}

TEST_P(LinuxFileNamespace, TruncateDistinguishesPipesFromUnspecifiedStreams) {
  EXPECT_EQ(call(ServiceKind::Ftruncate, 0, 2), uint64_t(-22));
  EXPECT_FALSE(call(ServiceKind::Ftruncate, 1, 2));
  auto &Pipe = Options.LinuxFiles->StreamMetadata[1];
  Pipe.Mode = 0010600;
  Pipe.BlockSize = 4096;
  llvm::cantFail(linux_model::validateFileOptions(*Options.LinuxFiles));
  auto Alias = call(ServiceKind::Dup, 1);
  ASSERT_TRUE(Alias);
  EXPECT_EQ(call(ServiceKind::Ftruncate, *Alias, 0), uint64_t(-22));
}

TEST_P(LinuxFileNamespace, ExtentSeekRequiresExplicitTrackedAllocation) {
  const auto FD = open("/files/data");
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 2, 0), 2u);
  for (unsigned Whence : {3u, 4u}) {
    EXPECT_FALSE(call(ServiceKind::Lseek, FD, 0, Whence));
    EXPECT_NE(Report.Diagnostic.find("tracked allocation"), std::string::npos);
    EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 2u);
  }
}

TEST_P(LinuxFileNamespace, ExtentQueriesKeepWriteMetadataAndBytesUntouched) {
  trackWrites();
  const auto FD = open("/files/data", 2);
  ASSERT_EQ(call(ServiceKind::Ftruncate, FD, 8192), 0u);
  const auto Before = stat(FD);
  Options.LinuxTime.reset();
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 4095, 3), 4095u);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 1, 4), 4096u);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 4096, 3), uint64_t(-6));
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 4096u);
  EXPECT_EQ(stat(FD), Before);
  ASSERT_EQ(call(ServiceKind::PRead, FD, Base + 512, 3, 0), 3u);
  EXPECT_EQ(bytes(Base + 512, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
}

TEST_P(LinuxFileNamespace, VectoredPayloadFaultsRetainPrefixAndLiveMetadata) {
  trackWrites();
  const auto FD = open("/files/data", 2), Alias = *call(ServiceKind::Dup, FD),
             Reader = open("/files/data");
  auto Expected = stat(FD);
  llvm::cantFail(cpu().write(Base + 512, {'W', 'X', 'Y'}));
  llvm::cantFail(cpu().write(Base + 4094, {'Z', 0xff}));
  llvm::cantFail(
      cpu().addressSpace()->protect(Base + 4096, 4096, UserAccessible));
  vectors({{Base + 512, 3}, {Base + 4094, 6}, {Base + 512, 1}});
  EXPECT_EQ(call(ServiceKind::WriteV, FD, Base + 256, 3), 5u);
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 5u);
  EXPECT_EQ(call(ServiceKind::Read, Reader, Base + 768, 32), 5u);
  EXPECT_EQ(bytes(Base + 768, 5),
            (std::vector<uint8_t>{'W', 'X', 'Y', 'Z', 0xff}));
  llvm::support::endian::write64le(Expected.data() + 48, 5);
  for (unsigned Offset : {88u, 104u}) {
    llvm::support::endian::write64le(Expected.data() + Offset, 100);
    llvm::support::endian::write64le(Expected.data() + Offset + 8, 123);
  }
  EXPECT_EQ(stat(FD), Expected);
  Options.LinuxTime->Clocks[0] = {101, 456};
  vectors({{Base + 4096, 1}});
  EXPECT_EQ(call(ServiceKind::WriteV, FD, Base + 256, 1), uint64_t(-14));
  EXPECT_EQ(call(ServiceKind::Lseek, Alias, 0, 1), 5u);
  for (unsigned Offset : {88u, 104u}) {
    llvm::support::endian::write64le(Expected.data() + Offset, 101);
    llvm::support::endian::write64le(Expected.data() + Offset + 8, 456);
  }
  EXPECT_EQ(stat(FD), Expected);
}

TEST_P(LinuxFileNamespace,
       VectoredImportPrecedesAccessModeButNotDescriptorLookup) {
  trackWrites();
  const auto FD = open("/files/data", 2), ReadOnly = open("/files/data");
  const auto Before = stat(FD);
  EXPECT_EQ(call(ServiceKind::WriteV, 99, UINT64_MAX, 1025), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::WriteV, ReadOnly, UINT64_MAX, 1025),
            uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::WriteV, ReadOnly, UINT64_MAX, 1), uint64_t(-14));
  vectors({{Base + 512, UINT64_MAX}});
  EXPECT_EQ(call(ServiceKind::WriteV, ReadOnly, Base + 256, 1), uint64_t(-22));
  vectors({{Base + 8192, 1}});
  EXPECT_EQ(call(ServiceKind::WriteV, ReadOnly, Base + 256, 1), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::WriteV, ReadOnly, UINT64_MAX, 0), uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::WriteV, FD, UINT64_MAX, 0), 0u);
  vectors({{Base + 8192, 0}});
  EXPECT_EQ(call(ServiceKind::WriteV, FD, Base + 256, 1), 0u);
  vectors({{Base + 512, 1}, {Layout.UserLimit, 0}});
  EXPECT_EQ(call(ServiceKind::WriteV, FD, Base + 256, 2), uint64_t(-14));
  EXPECT_EQ(stat(FD), Before);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 0u);
}

TEST_P(LinuxFileNamespace, VectoredFilesReuseEachSelectedKernelImporter) {
  const auto FD = open("/files/data", 2);
  struct Policy {
    AndroidGKIKernel Kernel;
    bool CopyAll;
  };
  const Policy Policies[] = {{AndroidGKIKernel::Android12_5_10, true},
                             {AndroidGKIKernel::Android13_5_10, true},
                             {AndroidGKIKernel::Android13_5_15, true},
                             {AndroidGKIKernel::Android14_5_15, true},
                             {AndroidGKIKernel::Android14_6_1, true},
                             {AndroidGKIKernel::Android15_6_6, false},
                             {AndroidGKIKernel::Android16_6_12, false},
                             {AndroidGKIKernel::Android17_6_18, false}};
  const auto Before = stat(FD);
  for (const auto &Policy : Policies) {
    SCOPED_TRACE(unsigned(Policy.Kernel));
    Options.LinuxKernel.emplace().GKI = Policy.Kernel;
    vectors({{Base, UINT64_MAX}}, Base + 4080);
    llvm::cantFail(
        cpu().addressSpace()->protect(Base + 4096, 4096, UserAccessible));
    EXPECT_EQ(call(ServiceKind::WriteV, FD, Base + 4080, 2),
              Policy.CopyAll ? uint64_t(-14) : uint64_t(-22));
    for (auto Kind : {ServiceKind::PReadV, ServiceKind::PWriteV})
      EXPECT_EQ(call(Kind, FD, Base + 4080, 2, 1),
                Policy.CopyAll ? uint64_t(-14) : uint64_t(-22));
    // A newer single-vector import caps before checking its original extent.
    // The explicit file reservation then refuses the large admitted write.
    vectors({{Base, Layout.UserLimit}});
    auto Result = call(ServiceKind::WriteV, FD, Base + 256, 1);
    if (Policy.CopyAll)
      EXPECT_EQ(Result, uint64_t(-14));
    else {
      EXPECT_FALSE(Result);
      EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
    }
    // Multi-vector import validates later extents even beyond the size cap.
    vectors({{Base, 0x7ffff000}, {Layout.UserLimit, 0}});
    EXPECT_EQ(call(ServiceKind::WriteV, FD, Base + 256, 2), uint64_t(-14));
    EXPECT_EQ(stat(FD), Before);
    EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 0u);
  }
}

TEST_P(LinuxFileNamespace,
       VectoredRefusalsLeaveMetadataBytesAndCursorUntouched) {
  trackWrites();
  Options.LinuxTime.reset();
  const auto FD = open("/files/data", 2);
  const auto Before = stat(FD);
  vectors({{Base + 512, 1}, {Base + 513, 1}});
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 8191, 0), 8191u);
  EXPECT_FALSE(call(ServiceKind::WriteV, FD, Base + 256, 2));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  EXPECT_EQ(stat(FD), Before);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 8191u);
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 0, 0), 0u);
  EXPECT_FALSE(call(ServiceKind::WriteV, FD, Base + 256, 2));
  EXPECT_NE(Report.Diagnostic.find("clock"), std::string::npos);
  EXPECT_EQ(stat(FD), Before);
  EXPECT_EQ(call(ServiceKind::Read, FD, Base + 768, 16), 3u);
  EXPECT_EQ(bytes(Base + 768, 3), (std::vector<uint8_t>{'a', 'b', 'c'}));
}

TEST_P(LinuxFileNamespace,
       VectoredAppendChecksCappedTotalAgainstOriginalCursor) {
  const auto FD = open("/files/data", 1 | 02000);
  const auto Before = stat(FD);
  ASSERT_EQ(call(ServiceKind::Lseek, FD, INT64_MAX, 0), uint64_t(INT64_MAX));
  vectors({{Base + 512, 1}});
  EXPECT_EQ(call(ServiceKind::WriteV, FD, Base + 256, 1), uint64_t(-22));
  EXPECT_EQ(call(ServiceKind::WriteV, FD, UINT64_MAX, 0), 0u);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), uint64_t(INT64_MAX));
  constexpr uint64_t Offset = INT64_MAX - 0x7ffff000;
  ASSERT_EQ(call(ServiceKind::Lseek, FD, Offset, 0), Offset);
  vectors({{Base, 0x7ffff001}});
  EXPECT_FALSE(call(ServiceKind::WriteV, FD, Base + 256, 1));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  EXPECT_EQ(call(ServiceKind::Write, FD, Base, 0x7ffff001), uint64_t(-22));
  EXPECT_EQ(stat(FD), Before);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), Offset);
}

TEST_P(LinuxFileNamespace,
       MaterializedVectorsUseLiveFilesAndWholeCallReservations) {
  trackWrites();
  Options.OutputLimit = 1;
  const auto FD = open("/files/data", 2), Reader = open("/files/data");
  EXPECT_EQ(call(ServiceKind::Dup2, FD, 2), 2u);
  const llvm::StringRef Buffers[] = {llvm::StringRef("A\0B", 3), "", "CD"};
  EXPECT_EQ(llvm::cantFail(Kernel->writeBuffers(2, Buffers)), 5u);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 5u);
  EXPECT_TRUE(Report.StandardError.empty());
  EXPECT_TRUE(Report.StandardOutput.empty());
  EXPECT_EQ(call(ServiceKind::Read, Reader, Base + 768, 32), 5u);
  EXPECT_EQ(bytes(Base + 768, 5),
            (std::vector<uint8_t>{'A', 0, 'B', 'C', 'D'}));
  auto Expected = stat(FD);
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 4095, 0), 4095u);
  EXPECT_EQ(llvm::cantFail(Kernel->writeBuffers(2, Buffers)), 5u);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 4100u);
  llvm::support::endian::write64le(Expected.data() + 48, 4100);
  llvm::support::endian::write64le(Expected.data() + 64, 16);
  EXPECT_EQ(stat(FD), Expected);
  ASSERT_EQ(call(ServiceKind::Lseek, Reader, 4093, 0), 4093u);
  EXPECT_EQ(call(ServiceKind::Read, Reader, Base + 768, 16), 7u);
  EXPECT_EQ(bytes(Base + 768, 7),
            (std::vector<uint8_t>{0, 0, 'A', 0, 'B', 'C', 'D'}));
  const auto Before = stat(FD);
  ASSERT_EQ(call(ServiceKind::Lseek, FD, 8190, 0), 8190u);
  EXPECT_FALSE(llvm::cantFail(Kernel->writeBuffers(2, Buffers)));
  EXPECT_NE(Report.Diagnostic.find("reservation"), std::string::npos);
  EXPECT_EQ(stat(FD), Before);
  EXPECT_EQ(call(ServiceKind::Lseek, FD, 0, 1), 8190u);
  EXPECT_EQ(llvm::cantFail(Kernel->writeBuffers(Reader, Buffers)),
            uint64_t(-9));
  EXPECT_EQ(call(ServiceKind::Close, 2), 0u);
  EXPECT_EQ(llvm::cantFail(Kernel->writeBuffers(2, Buffers)), uint64_t(-9));
}

INSTANTIATE_TEST_SUITE_P(LP64, LinuxFileNamespace,
                         testing::Values(GuestArchitecture::X64,
                                         GuestArchitecture::AArch64));
} // namespace
} // namespace neverd::emulation
