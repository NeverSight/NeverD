//===- AArch64LinuxExceptionTests.cpp - Linux fault-only roots ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/support/BinaryEncoding.h"

#include <cstdint>
#include <memory>
#include <utility>

using namespace neverd;

namespace {

TEST(AArch64LinuxAssembly, PrivateCallsNeedACompleteFamily) {
  constexpr va_t Base = 0x4000;
  constexpr va_t First = Base + 64;
  constexpr va_t Vector = First + 5 * 16;
  using ABI = AArch64LinuxRoutineABI;
  for (const bool Recent : {false, true}) {
    for (const unsigned Fault : {0u, 1u, 2u, 3u, 4u}) {
      SCOPED_TRACE(Fault);
      BinaryImage Image;
      Image.Arch = Arch::AArch64;
      Image.Bits = Bitness::Bits64;
      Image.Format = BinaryFormat::ELF;
      Image.Base = Base;
      Segment Text;
      Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Text.VA = Base;
      Text.Size = Text.FileSz = 256;
      Text.Data.resize(Text.Size);
      auto put = [&](va_t Address, uint32_t Word) {
        writeLE<uint32_t>(Text.Data.data() + (Address - Base), Word);
      };
      put(Base + 0x38, 0x644d5241);
      for (va_t PC = First; PC < Vector; PC += 16) {
        put(PC, 0xd65f03c0); // ret
        for (unsigned I : {4u, 8u, 12u})
          put(PC + I, 0xd503201f);
      }
      put(Vector, 0x54fffe03);     // b.lo scalar (-64)
      put(Vector + 4, 0x97fffff7); // bl first private label (-36)
      put(Vector + 8, Fault == 1 ? 0x97fffff6 : 0x97fffffa); // bl second (-24)
      put(Vector + 12, Fault == 2 ? 0x54000040 : 0xd503201f);
      put(Vector + 16, 0xd65f03c0);
      Image.Segments.push_back(std::move(Text));
      auto &Section = Image.Sections.emplace_back();
      Section.Name = ".text";
      Section.VA = Base;
      Section.Size = 256;
      // Deliberately unsorted. A separate C symbol has the scalar spelling.
      Image.addSymbol("poly1305_blocks", Vector + 64, 4, true);
      Image.addSymbol("poly1305_blocks_neon", Vector, 20, true);
      Image.addSymbol(Recent ? "poly1305_blocks_arm64" : "poly1305_blocks",
                      First + 16, 4, true);
      Image.addSymbol(Recent ? "poly1305_block_init" : "poly1305_init_arm64",
                      First, 4, true);
      Image.addSymbol("poly1305_emit", First + 32, 4, true);
      Image.addSymbol("poly1305_mult", First + 48, Fault == 3 ? 8 : 4, true);
      Image.addSymbol("poly1305_splat", First + (Fault == 4 ? 63 : 64), 4,
                      true);
      readAArch64LinuxKernelMetadata(Image, {});
      const auto *Kernel = Image.AArch64LinuxKernel.get();
      if (Fault) {
        EXPECT_FALSE(Kernel && Kernel->RoutineABIs.contains(Vector));
        EXPECT_FALSE(Kernel && Kernel->RoutineABIs.contains(First + 48));
        continue;
      }
      ASSERT_NE(Kernel, nullptr);
      const auto &Roles = Kernel->RoutineABIs;
      EXPECT_FALSE(Roles.contains(Vector + 64));
      for (va_t PC = First; PC <= Vector; PC += 16)
        ASSERT_TRUE(Roles.contains(PC));
      EXPECT_EQ(Roles.at(First), ABI::Poly1305Init);
      EXPECT_EQ(Roles.at(First + 16), ABI::Poly1305Blocks);
      EXPECT_EQ(Roles.at(First + 32), ABI::Poly1305Emit);
      EXPECT_EQ(Roles.at(First + 48), ABI::MachineContinuation);
      EXPECT_EQ(Roles.at(First + 64), ABI::MachineContinuation);
      EXPECT_EQ(Roles.at(Vector), ABI::Poly1305BlocksNeon);
    }
  }
}

// Exercise the CFG consumer of the already verified pair. The CLI tests
// build the actual PREL32 tables, including malformed pairs.
TEST(AArch64LinuxException, GuestFixupHasNoOrdinaryPredecessor) {
  constexpr va_t Entry = 0x1024, First = Entry + 4, Handler = Entry + 16;
  constexpr va_t Records = 0x3000;
  constexpr uint32_t Words[] = {
      0xd50344ff, 0xd5033fdf, 0xd50344df, 0xd65f03c0, // unmask; isb; mask; ret
      0xd50344df, 0xd2b00000, 0xaa050000, 0xd65f03c0, // mask; mov; orr; ret
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Base = Entry;
  Segment Text;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.VA = Entry;
  Text.Size = Text.FileSz = sizeof(Words);
  Text.Data.resize(Text.Size);
  size_t Offset = 0;
  for (uint32_t Word : Words) {
    writeLE<uint32_t>(Text.Data.data() + Offset, Word);
    Offset += 4;
  }
  Image.Segments.push_back(std::move(Text));
  Image.addSymbol("exit", Entry, sizeof(Words), true);
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->GuestExitWindows.push_back({Entry, First, Entry + sizeof(Words)});
  for (unsigned I : {0u, 1u})
    Kernel->ExceptionSites.push_back({First + I * 4, Handler, Records + I * 8,
                                      AArch64LinuxExceptionSite::KVM});
  Image.AArch64LinuxKernel = Kernel;
  Decoder Decode;
  ASSERT_TRUE(Decode.init(Image));
  Decode.setStrict(true);
  CFGBuilder Builder;
  auto F = Builder.build(Image, Decode, Entry);
  ASSERT_TRUE(F.hasCompleteLiftCoverage());
  auto *To = F.blockFor(Handler);
  ASSERT_NE(To, nullptr);
  EXPECT_TRUE(To->Preds.empty());
  EXPECT_TRUE(To->Succs.empty());
  EXPECT_TRUE(F.ModuleAnalysisRoots.contains(Handler));
  EXPECT_FALSE(F.OrdinaryModuleAnalysisRoots.contains(Handler));
  ASSERT_EQ(To->ExceptionalPreds.size(), 2u);
  for (va_t PC : {First, First + 4}) {
    auto *From = F.blockFor(PC);
    ASSERT_NE(From, nullptr);
    EXPECT_EQ(From->StartAddr, PC);
    EXPECT_EQ(From->EndAddr, PC + 4);
    ASSERT_EQ(From->ExceptionalSuccs.size(), 1u);
    const auto &Edge = From->ExceptionalSuccs.front();
    EXPECT_EQ(Edge.Kind, ExceptionalEdgeKind::LinuxFixup);
    EXPECT_EQ(Edge.SourceVA, PC);
    EXPECT_EQ(Edge.BlockId, To->Id);
    EXPECT_EQ(Edge.TargetVA, Handler);
  }
  for (va_t Edit : {Records, Records + 15, First - 1, Handler + 4}) {
    Image.BytePatchRanges = {{Edit, 1}};
    auto Edited = Builder.build(Image, Decode, Entry);
    EXPECT_EQ(Edited.blockFor(Handler), nullptr);
    for (const auto &Block : Edited.Blocks)
      EXPECT_TRUE(Block.ExceptionalSuccs.empty());
  }
}

TEST(AArch64LinuxAlternative, LoadProofRequiresBothWordsAndTheTable) {
  constexpr va_t Site = 0x1020, Copy = 0x1260, Table = 0x3000;
  BinaryImage Image;
  AArch64LinuxKernelMetadata Kernel;
  Kernel.TableStart = Table;
  Kernel.TableSize = 24;
  using Load = AArch64LinuxKernelMetadata::LoadAlternative;
  Kernel.LoadAlternatives.try_emplace(Site, Load{Copy, 9, 2, Load::Form::RCpc});
  ASSERT_NE(Kernel.loadAlternative(Image, Site), nullptr);
  EXPECT_EQ(Kernel.loadAlternative(Image, Copy), nullptr);
  for (va_t Edit :
       {Site - 1, Site + 4, Copy - 1, Copy + 4, Table - 1, Table + 24}) {
    Image.BytePatchRanges = {{Edit, 1}};
    EXPECT_NE(Kernel.loadAlternative(Image, Site), nullptr);
  }
  for (va_t Edit : {Site, Site + 3, Copy, Copy + 3, Table, Table + 23}) {
    Image.BytePatchRanges = {{Edit, 1}};
    EXPECT_EQ(Kernel.loadAlternative(Image, Site), nullptr);
  }
}

TEST(AArch64LinuxException, NestedFixupProofIncludesCodeAndBothRecords) {
  constexpr va_t Entry = 0x1200, Fix = 0x2800, Records = 0x5040;
  AArch64LinuxKernelMetadata Kernel;
  Kernel.ExceptionBodies.emplace(
      Entry,
      AArch64LinuxKernelMetadata::ExceptionBody{Entry + 12, Fix, Fix + 12});
  Kernel.ExceptionSites = {
      {Entry + 4, Fix, Records, AArch64LinuxExceptionSite::Legacy},
      {Fix, Fix + 8, Records + 8, AArch64LinuxExceptionSite::Legacy}};
  BinaryImage Image;
  for (va_t Edit :
       {Entry - 1, Entry + 12, Fix - 1, Fix + 12, Records - 1, Records + 16}) {
    Image.BytePatchRanges = {{Edit, 1}};
    const auto Paths = Kernel.assemblyExceptions(Image, Entry);
    ASSERT_EQ(Paths.Main.size(), 1u);
    ASSERT_EQ(Paths.Fragment.size(), 1u);
    EXPECT_EQ(Paths.Main.front().Fixup, Paths.Fragment.front().PC);
    EXPECT_EQ(Paths.Fragment.front().Fixup, Fix + 8);
    EXPECT_EQ(Paths.Guest, nullptr);
    EXPECT_TRUE(Kernel.assemblyExceptions(Image, Fix).Main.empty());
  }
  for (va_t Edit : {Entry + 11, Fix, Fix + 11, Records + 7, Records + 15}) {
    Image.BytePatchRanges = {{Edit, 1}};
    const auto Paths = Kernel.assemblyExceptions(Image, Entry);
    EXPECT_TRUE(Paths.Main.empty());
    EXPECT_TRUE(Paths.Fragment.empty());
  }
}

} // namespace
