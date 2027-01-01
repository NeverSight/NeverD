//===- MIPSLoaderTests.cpp - MIPS ELF profile and mapping tests ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Independently encoded ELF fixtures exercise width, byte order and ABI
/// admission without depending on a host MIPS cross compiler.
///
//===----------------------------------------------------------------------===//

#include "MIPSFixtures.h"
#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/DWARF/EHFrame.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/ELF/ELFProgramMetadata.h"
#include "neverd/loader/FunctionDiscovery.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/MipsABIFlags.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace neverd;

namespace {

using mips_test::ELFBytes;

class MIPSLoader : public ::testing::TestWithParam<Arch> {};

struct ProcedureELF : ELFBytes {
  static constexpr size_t Headers = 0x280;
  const size_t Width = Is64 ? 8 : 4;
  const size_t HeaderSize = Is64 ? 64 : 40;
  const size_t Text = Headers + HeaderSize;
  const size_t PDR = Headers + 2 * HeaderSize;

  void section(size_t H, unsigned Name, unsigned Type, unsigned Flags,
               unsigned Address, unsigned Offset, unsigned Size) {
    put(H, Name, 4);
    put(H + 4, Type, 4);
    put(H + 8, Flags, Width);
    put(H + 8 + Width, Address, Width);
    put(H + 8 + 2 * Width, Offset, Width);
    put(H + 8 + 3 * Width, Size, Width);
    put(H + 16 + 4 * Width, 4, Width);
  }

  explicit ProcedureELF(Arch A) : ELFBytes(A) {
    using namespace llvm::ELF;
    Bytes.resize(Headers + 4 * HeaderSize);
    put(Is64 ? 40 : 32, Headers, Width);
    put(Is64 ? 60 : 48, 4, 2);
    put(Is64 ? 62 : 50, 3, 2);
    const char Names[] = "\0.text\0.pdr\0.shstrtab\0parent\0.symtab";
    std::copy(std::begin(Names), std::end(Names), Bytes.begin() + 0x220);
    section(Text, 1, SHT_PROGBITS, SHF_EXECINSTR | SHF_ALLOC, 0x10100, 0x100,
            24);
    section(PDR, 7, SHT_PROGBITS, 0, 0, 0x120, 8 * 32);
    section(PDR + HeaderSize, 12, SHT_STRTAB, 0, 0, 0x220, sizeof(Names));
    for (size_t I : {0x108, 0x110}) {
      put(I, 0x03e00008, 4);     // jr ra
      put(I + 4, 0x24020007, 4); // li v0,7
    }
    // Procedure addresses are words even for n64. The records need not
    // be ordered and the assembler may emit zeroes without a .frame.
    put(0x120, 0x10110, 4);
    put(0x120 + 24, 29, 4);
    put(0x120 + 28, 31, 4);
    put(0x140, 0x10100, 4);
    put(0x160, 0x10108, 4);
    put(0x180, 0x10110, 4);
    put(0x1a0, 0, 4);       // discarded section
    put(0x1c0, 0x1010a, 4); // not a classic instruction boundary
    put(0x1e0, 0x10118, 4); // mapped, outside .text
    put(0x200, 0x10120, 4); // unmapped
  }

  void addNamedFunction() {
    const size_t H = Headers + 4 * HeaderSize;
    Bytes.resize(H + HeaderSize);
    put(Is64 ? 60 : 48, 5, 2);
    const size_t EntrySize = Is64 ? 24 : 16;
    section(H, 29, llvm::ELF::SHT_SYMTAB, 0, 0, 0x248, 2 * EntrySize);
    put(H + 8 + 4 * Width, 3, 4);
    put(H + 12 + 4 * Width, 1, 4);
    put(H + 16 + 5 * Width, EntrySize, Width);
    const size_t S = 0x248 + EntrySize;
    put(S, 22, 4);                     // parent
    put(S + (Is64 ? 4 : 12), 0x12, 1); // STB_GLOBAL, STT_FUNC
    put(S + (Is64 ? 6 : 14), 1, 2);    // .text
    put(S + Width, 0x10100, Width);
    put(S + 2 * Width, 16, Width);
  }
};

TEST_P(MIPSLoader, ProcedureDescriptorsRecoverDistinctLinkedEntriesOnly) {
  for (bool N32 : {false, true}) {
    ProcedureELF File(GetParam());
    if (N32 && File.Is64)
      continue;
    if (N32)
      File.put(36, 0x80000020, 4);
    for (unsigned Type : {llvm::ELF::ET_EXEC, llvm::ELF::ET_DYN}) {
      SCOPED_TRACE(N32);
      SCOPED_TRACE(Type);
      File.put(16, Type, 2);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      EXPECT_EQ(isMIPSN32(Image->Arch), N32);
      std::vector<va_t> Entries;
      for (const auto &S : Image->Symbols)
        if (S.IsFunc) {
          EXPECT_FALSE(S.IsBoundaryGuess);
          EXPECT_EQ(S.Size, 0u);
          Entries.push_back(S.Addr);
        }
      std::sort(Entries.begin(), Entries.end());
      EXPECT_EQ(Entries, (std::vector<va_t>{0x10100, 0x10108, 0x10110}));
    }
  }
}

TEST_P(MIPSLoader, ProcedureDescriptorsPreserveNamedFunctionExtents) {
  ProcedureELF File(GetParam());
  File.addNamedFunction();
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  std::vector<va_t> Entries;
  for (const auto &S : Image->Symbols) {
    if (!S.IsFunc)
      continue;
    Entries.push_back(S.Addr);
    if (S.Addr == 0x10100) {
      EXPECT_EQ(S.Name, "parent");
      EXPECT_EQ(S.Size, 16u);
    }
  }
  std::sort(Entries.begin(), Entries.end());
  EXPECT_EQ(Entries, (std::vector<va_t>{0x10100, 0x10110}));
}

TEST_P(MIPSLoader, ProcedureDescriptorsDoNotReadAcrossTheTextExtent) {
  ProcedureELF File(GetParam());
  // Only three bytes at the last purported entry belong to .text.
  File.put(File.Text + 8 + 3 * File.Width, 19, File.Width);
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(Image->hasFunctionSymbolAt(0x10108));
  EXPECT_FALSE(Image->hasFunctionSymbolAt(0x10110));
}

TEST_P(MIPSLoader, RetainedObjectAddressRequiresOneReadOnlyLinkedWord) {
  using namespace llvm::ELF;
  enum class Case { Valid, Writable, WrongObject, Duplicate, Overlap };
  for (bool N32 : {false, true}) {
    for (auto C : {Case::Valid, Case::Writable, Case::WrongObject,
                   Case::Duplicate, Case::Overlap}) {
      ProcedureELF File(GetParam());
      if (N32 && File.Is64)
        continue;
      SCOPED_TRACE(N32);
      SCOPED_TRACE(int(C));
      if (N32)
        File.put(36, 0x80000020, 4);
      File.addNamedFunction();
      const size_t Width = File.Width;
      const size_t P = File.Is64 ? 120 : 84;
      constexpr va_t Cell = 0x20120;
      constexpr va_t Object = Cell + 8;
      // Replace the procedure table with a data segment and a pointer to
      // its second word. The linked bytes already include the relocation.
      File.put(File.Is64 ? 56 : 44, 2, 2);
      File.put(P, PT_LOAD, 4);
      File.put(P + (File.Is64 ? 4 : 24),
               C == Case::Writable ? PF_R | PF_W : PF_R, 4);
      File.put(P + Width, 0x120, Width);
      File.put(P + 2 * Width, Cell, Width);
      File.put(P + 3 * Width, Cell, Width);
      File.put(P + 4 * Width, 16, Width);
      File.put(P + 5 * Width, 16, Width);
      File.put(P + (File.Is64 ? 48 : 28), Width, Width);
      File.section(File.PDR, 0, SHT_PROGBITS, SHF_ALLOC, Cell, 0x120, 16);
      File.put(0x120, C == Case::WrongObject ? Cell : Object, Width);
      const size_t S = 0x248 + (File.Is64 ? 24 : 16);
      File.put(S + (File.Is64 ? 4 : 12), (STB_GLOBAL << 4) | STT_OBJECT, 1);
      File.put(S + (File.Is64 ? 6 : 14), 2, 2);
      File.put(S + Width, Object, Width);
      File.put(S + 2 * Width, Width, Width);
      const size_t H = File.Headers + 5 * File.HeaderSize;
      const size_t Offset = H + File.HeaderSize;
      const unsigned Count = C == Case::Duplicate || C == Case::Overlap ? 2 : 1;
      const unsigned EntrySize = 2 * Width;
      File.Bytes.resize(Offset + Count * EntrySize);
      File.put(File.Is64 ? 60 : 48, 6, 2);
      File.section(H, 0, SHT_REL, 0, 0, Offset, Count * EntrySize);
      File.put(H + 8 + 4 * Width, 4, 4);
      File.put(H + 12 + 4 * Width, 2, 4);
      File.put(H + 16 + 5 * Width, EntrySize, Width);
      for (unsigned I = 0; I < Count; ++I) {
        const auto R = Offset + I * EntrySize;
        File.put(R, Cell + (C == Case::Overlap ? I : 0), Width);
        if (File.Is64) {
          File.put(R + Width, 1, 4);
          File.Bytes[R + 15] = R_MIPS_64;
        } else
          File.put(R + Width, (1u << 8) | R_MIPS_32, Width);
      }
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->DataPtrRelocSlots.contains(Cell));
      if (C == Case::Valid) {
        ASSERT_TRUE(Image->BoundObjectCells.contains(Cell));
        EXPECT_EQ(Image->BoundObjectCells.at(Cell), Object);
      } else
        EXPECT_FALSE(Image->BoundObjectCells.contains(Cell));
    }
  }
}

TEST_P(MIPSLoader, ProcedureDescriptorsWithRelocationsNeedResolution) {
  ProcedureELF File(GetParam());
  File.addNamedFunction();
  const size_t H = File.Headers + 5 * File.HeaderSize;
  const unsigned EntrySize = 2 * File.Width;
  const size_t Offset = H + File.HeaderSize;
  File.Bytes.resize(Offset + EntrySize);
  File.put(File.Is64 ? 60 : 48, 6, 2);
  File.section(H, 0, llvm::ELF::SHT_REL, 0, 0, Offset, EntrySize);
  File.put(H + 8 + 4 * File.Width, 4, 4);  // .symtab
  File.put(H + 12 + 4 * File.Width, 2, 4); // .pdr
  File.put(H + 16 + 5 * File.Width, EntrySize, File.Width);
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(Image->hasFunctionSymbolAt(0x10100));
  EXPECT_FALSE(Image->hasFunctionSymbolAt(0x10110));
}

TEST_P(MIPSLoader, ProcedureDescriptorsRequireUnambiguousFileBackedCode) {
  const auto Check = [&](auto Change) {
    ProcedureELF File(GetParam());
    Change(File);
    auto Image = ELFLoader().loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_TRUE(std::none_of(Image->Symbols.begin(), Image->Symbols.end(),
                             [](const Symbol &S) { return S.IsFunc; }));
  };
  Check([](ProcedureELF &File) {
    File.put(File.Text + 4, llvm::ELF::SHT_NOBITS, 4);
  });
  Check([](ProcedureELF &File) {
    File.put(File.Text + 8 + 2 * File.Width, 0x104, File.Width);
  });
  Check([](ProcedureELF &File) {
    File.put(File.PDR + 8, llvm::ELF::SHF_WRITE, File.Width);
  });
  Check([](ProcedureELF &File) {
    File.put(File.Is64 ? 48 : 36, File.Is64 ? 0x82000000 : 0x72001000, 4);
    File.put(24, 0x10101, File.Width);
  });
  if (isMIPS64(GetParam()))
    Check([](ProcedureELF &File) {
      // A second executable mapping has the same low address bits.
      File.put(56, 2, 2);
      File.put(120, llvm::ELF::PT_LOAD, 4);
      File.put(124, llvm::ELF::PF_R | llvm::ELF::PF_X, 4);
      File.put(128, 0x100, 8);
      File.put(136, 0x100010100, 8);
      File.put(144, 0x100010100, 8);
      File.put(152, 24, 8);
      File.put(160, 24, 8);
      File.put(168, 4, 8);
    });
}

TEST_P(MIPSLoader, RejectsMalformedProcedureDescriptorSizes) {
  for (bool Short : {false, true}) {
    ProcedureELF File(GetParam());
    if (Short)
      File.put(File.PDR + 8 + 3 * File.Width, 33, File.Width);
    else
      File.put(File.PDR + 16 + 5 * File.Width, 16, File.Width);
    auto Image = ELFLoader().loadBuffer(File.buffer());
    ASSERT_FALSE(bool(Image));
    EXPECT_NE(llvm::toString(Image.takeError()).find(".pdr"),
              std::string::npos);
  }
}

TEST_P(MIPSLoader, RejectsOverlappingProcedureTables) {
  ProcedureELF File(GetParam());
  const size_t H = File.Headers + 4 * File.HeaderSize;
  File.Bytes.resize(H + File.HeaderSize);
  File.put(File.Is64 ? 60 : 48, 5, 2);
  File.section(H, 7, llvm::ELF::SHT_PROGBITS, 0, 0, 0x140, 32);
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_FALSE(bool(Image));
  EXPECT_NE(llvm::toString(Image.takeError()).find(".pdr"), std::string::npos);
}

TEST(MIPSDynamicImports, VersionRequirementsSurviveRemovalOfSectionHeaders) {
  for (const char *Name : {"mips64n32-released", "mips64n32el-released"}) {
    SCOPED_TRACE(Name);
    const auto File = std::filesystem::path(__FILE__)
                          .parent_path()
                          .parent_path()
                          .parent_path() /
                      "safety/fixtures/elf-profiles/binaries/ownership" / Name;
    auto Buffer = llvm::MemoryBuffer::getFile(File.string());
    ASSERT_TRUE(Buffer);
    std::string Bytes = (*Buffer)->getBuffer().str();
    ASSERT_GE(Bytes.size(), 52u);
    // ELF32 e_shoff and e_sh{entsize,num,strndx} in either byte order.
    std::fill_n(Bytes.begin() + 32, 4, 0);
    std::fill_n(Bytes.begin() + 46, 6, 0);
    auto Image = ELFLoader().loadBuffer(llvm::MemoryBufferRef(Bytes, Name));
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_TRUE(Image->MIPS);
    EXPECT_EQ(Image->MIPS->RequiredImportVersions.size(), 2u);
    for (const auto &[Slot, Required] : Image->MIPS->RequiredImportVersions) {
      const auto *I = Image->findImportAt(Slot);
      ASSERT_NE(I, nullptr);
      EXPECT_EQ(I->IATAddr, Slot);
      EXPECT_TRUE(I->Name == "malloc" || I->Name == "free");
      EXPECT_EQ(Required.Library, "libc.so.6");
      EXPECT_EQ(Required.Version, "GLIBC_2.0");
    }
    auto Tags = readELFProgramDynamicTable(*Image);
    ASSERT_TRUE(bool(Tags)) << llvm::toString(Tags.takeError());
    const auto It = llvm::find_if(*Tags, [](const auto &Tag) {
      return Tag.Tag == llvm::ELF::DT_VERNEED;
    });
    ASSERT_NE(It, Tags->end());
    const auto Offset = Image->vaToFileOffset(It->Value);
    ASSERT_LE(Offset, Bytes.size() - 16);
    // An auxiliary list cannot start inside the version-need record itself.
    std::fill_n(Bytes.begin() + Offset + 8, 4, 0);
    auto Invalid = ELFLoader().loadBuffer(llvm::MemoryBufferRef(Bytes, Name));
    ASSERT_FALSE(bool(Invalid));
    EXPECT_NE(llvm::toString(Invalid.takeError())
                  .find("invalid version requirements"),
              std::string::npos);
  }
}

TEST_P(MIPSLoader, MapsLinkedImageAndReadsTargetOrderPointers) {
  ELFBytes File(GetParam());
  ELFLoader Loader;
  EXPECT_EQ(llvm::toString(Loader.validateBuffer(File.buffer())), "");
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Arch, GetParam());
  EXPECT_EQ(Image->getPointerSize(), File.Is64 ? 8u : 4u);
  EXPECT_EQ(Image->Entry, 0x10100u);
  ASSERT_TRUE(Image->MIPS);
  EXPECT_EQ(Image->MIPS->ABI, File.Is64 ? MIPSABI::N64 : MIPSABI::O32);
  EXPECT_FALSE(Image->MIPS->HasABIFlags);
  EXPECT_FALSE(Image->MIPS->EntryGP);
  const uint64_t Expected =
      File.Is64 ? (File.Little ? 0x8877665544332211ull : 0x1122334455667788ull)
                : (File.Little ? 0x44332211ull : 0x11223344ull);
  const auto Values = Image->readPtrArray(0x10110, 1);
  ASSERT_EQ(Values.size(), 1u);
  EXPECT_EQ(Values.front(), Expected);
  ASSERT_TRUE(Image->patchPtr(0x10110, 0x1020304050607080ull));
  const uint8_t *Patched = Image->readVA(0x10110, File.Is64 ? 8 : 4);
  ASSERT_NE(Patched, nullptr);
  EXPECT_EQ(Patched[0], File.Little ? 0x80 : (File.Is64 ? 0x10 : 0x50));
  EXPECT_EQ(Patched[(File.Is64 ? 8 : 4) - 1],
            File.Little ? (File.Is64 ? 0x10 : 0x50) : 0x80);
}

TEST(MIPSN32Loader, IdentifiesELF32With64BitGPRsInBothByteOrders) {
  for (const bool Little : {false, true}) {
    ELFBytes File(Little ? Arch::MIPS32EL : Arch::MIPS32);
    File.abiFlags();
    File.put(36, 0xa0000020, 4); // MIPS64r6, ABI2, ELFCLASS32.
    File.Bytes[0xe2] = 64;
    File.Bytes[0xe3] = 6;
    File.Bytes[0xe4] = File.Bytes[0xe5] = 2;
    File.Bytes[0xe7] = 1;
    ELFLoader Loader;
    std::vector<LoadCandidate> Rows;
    ELFLoader::identify(File.buffer(), Rows);
    ASSERT_EQ(Rows.size(), 1u);
    ASSERT_TRUE(Rows[0].Loadable) << Rows[0].Reason;
    EXPECT_EQ(llvm::toString(Loader.validateBuffer(File.buffer())), "");
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    const Arch A = Little ? Arch::MIPS64N32EL : Arch::MIPS64N32;
    EXPECT_EQ(Rows[0].TheArch, A);
    EXPECT_EQ(Image->Arch, A);
    EXPECT_EQ(Image->getPointerSize(), 4u);
    EXPECT_EQ(Image->MIPS->ABI, MIPSABI::N32);
    File.Bytes[0xe4] = 1;
    auto Invalid = Loader.loadBuffer(File.buffer());
    ASSERT_FALSE(bool(Invalid));
    EXPECT_EQ(llvm::toString(Loader.validateBuffer(File.buffer())),
              llvm::toString(Invalid.takeError()));
  }
}

TEST(MIPSO32Loader, MIPS64CompatibilityModeRetainsReleaseAndPointerWidth) {
  using namespace llvm::ELF;
  ELFLoader Loader;
  for (bool Little : {false, true}) {
    for (unsigned Revision : {1u, 2u, 3u, 5u, 6u}) {
      SCOPED_TRACE(Revision);
      ELFBytes File(Little ? Arch::MIPS32EL : Arch::MIPS32);
      const uint32_t ISA = Revision == 1   ? EF_MIPS_ARCH_64
                           : Revision == 6 ? EF_MIPS_ARCH_64R6
                                           : EF_MIPS_ARCH_64R2;
      File.put(36, ISA | EF_MIPS_32BITMODE | EF_MIPS_ABI_O32, 4);
      File.abiFlags();
      File.Bytes[0xe2] = 64;
      File.Bytes[0xe3] = Revision;
      File.Bytes[0xe4] = File.Bytes[0xe5] = 2;
      File.Bytes[0xe7] = 6;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      EXPECT_EQ(Image->Arch, Little ? Arch::MIPS64O32EL : Arch::MIPS64O32);
      EXPECT_EQ(Image->getPointerSize(), 4u);
      EXPECT_EQ(Image->MIPS->ABI, MIPSABI::O32);
      EXPECT_EQ(Image->MIPS->ISARevision, Revision);
      EXPECT_TRUE(Image->MIPS->hasScalarFP64ABI(Image->Arch));
      File.Bytes[0xe2] = 32;
      auto Conflict = Loader.loadBuffer(File.buffer());
      ASSERT_FALSE(bool(Conflict));
      llvm::consumeError(Conflict.takeError());
    }
  }
}

TEST(MIPSHistoricalLoader, MIPSIIIO32RetainsMachineAndABIWidths) {
  for (bool Little : {false, true}) {
    const Arch A = Little ? Arch::MIPS64O32EL : Arch::MIPS64O32;
    for (unsigned GPR : {0u, 1u, 2u, 3u}) {
      ELFBytes File(Little ? Arch::MIPS32EL : Arch::MIPS32);
      File.put(36, 0x20001101, 4); // GNU-linked MIPS III ELF32/o32.
      File.abiFlags();
      File.Bytes[0xe2] = 3;
      File.Bytes[0xe3] = 0;
      File.Bytes[0xe4] = GPR; // GNU emits 1, Clang can emit 2.
      File.Bytes[0xe5] = 1;
      File.Bytes[0xe7] = 1;
      std::vector<LoadCandidate> Rows;
      ELFLoader::identify(File.buffer(), Rows);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_EQ(Rows.size(), 1u);
      if (GPR != 1 && GPR != 2) {
        EXPECT_FALSE(Rows[0].Loadable);
        ASSERT_FALSE(bool(Image));
        llvm::consumeError(Image.takeError());
        continue;
      }
      ASSERT_TRUE(Rows[0].Loadable) << Rows[0].Reason;
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      EXPECT_EQ(Rows[0].TheArch, A);
      EXPECT_EQ(Image->Arch, A);
      EXPECT_EQ(Image->getPointerSize(), 4u);
      EXPECT_EQ(Image->MIPS->ABI, MIPSABI::O32);
      EXPECT_TRUE(Image->MIPS->hasScalarFP32ABI(A));
      EXPECT_FALSE(Image->MIPS->hasScalarFP64ABI(A));
    }
    ELFBytes GP(Little ? Arch::MIPS32EL : Arch::MIPS32);
    GP.put(36, 0x20001000, 4);
    GP.globalPointer(0xfedc8000);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(GP.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->MIPS->EntryGP, 0xfffffffffedc8000ull);
    const auto &TRI = getTargetRegInfo(A);
    EXPECT_EQ(TRI.addressRegisterBytes(), 8u);
    EXPECT_EQ(TRI.integerReturnWordBytes(), 4u);
    EXPECT_EQ(TRI.integerReturnWordOffset(0), Little ? 0u : 4u);
    const auto Layout = TRI.integerArgumentLayout(BinaryFormat::ELF);
    EXPECT_EQ(Layout.Registers.size(), 4u);
    EXPECT_EQ(Layout.SlotBytes, 4u);
    EXPECT_EQ(Layout.EntryStackBase, 16);
    EXPECT_EQ(guaranteedEntryStackAlignment(A, BinaryFormat::ELF), 8u);
    EXPECT_STREQ(TRI.GetRegName(mipsreg::r(8), 8), "t0");
    EXPECT_EQ(TRI.callPreservedPrefixSize(mipsreg::r(16), 8), 4u);
  }
}

TEST_P(MIPSLoader, GlobalPointerUsesLinkedRegisterInfoAndPhysicalGPRWidth) {
  ELFLoader Loader;
  for (bool N32 : {false, true}) {
    ELFBytes File(GetParam());
    if (N32 && File.Is64)
      continue;
    if (N32)
      File.put(36, 0x80000020, 4); // ELF32, MIPS64r2, ABI2.
    const uint64_t GP = File.Is64 ? 0x12345678fedc8000ull : 0xfedc8000;
    File.globalPointer(GP);
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    const uint64_t WideGP = N32 ? 0xfffffffffedc8000ull : GP;
    EXPECT_EQ(Image->MIPS->EntryGP, WideGP);
    EXPECT_FALSE(Image->MIPS->PICGP);

    const uint32_t Flags = File.Is64 ? 0x80000000
                           : N32     ? 0x80000020
                                     : 0x70001000;
    for (unsigned Extra : {2u, 4u, 0u}) {
      if (!Extra)
        File.put(16, 3, 2); // ET_DYN
      File.put(File.Is64 ? 48 : 36, Flags | Extra, 4);
      auto PositionIndependent = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(PositionIndependent))
          << llvm::toString(PositionIndependent.takeError());
      EXPECT_FALSE(PositionIndependent->MIPS->EntryGP);
      if (Extra)
        EXPECT_EQ(PositionIndependent->MIPS->PICGP, WideGP);
      else
        EXPECT_FALSE(PositionIndependent->MIPS->PICGP);
    }
  }
}

TEST_P(MIPSLoader, SectionAndProgramGlobalPointerRecordsMustAgree) {
  ELFBytes File(GetParam());
  File.globalPointer(0x18340);
  const size_t Width = File.Is64 ? 8 : 4, Header = File.Is64 ? 64 : 40;
  File.Bytes.resize(0x180 + 2 * Header);
  File.put(File.Is64 ? 40 : 32, 0x180, Width); // Section table.
  File.put(File.Is64 ? 60 : 48, 2, 2);
  const size_t Section = 0x180 + Header;
  File.put(Section + 4, File.Is64 ? 0x7000000d : 0x70000006, 4);
  File.put(Section + (File.Is64 ? 24 : 16), 0x120, Width);
  const size_t Size = File.Is64 ? 48 : 24;
  File.put(Section + (File.Is64 ? 32 : 20), Size, Width);
  std::copy_n(File.Bytes.begin() + 0xb8, Size, File.Bytes.begin() + 0x120);
  ELFLoader Loader;
  for (unsigned Programs : {1u, 2u}) {
    File.put(File.Is64 ? 56 : 44, Programs, 2);
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->MIPS->EntryGP, 0x18340u);
  }
  File.put(0x120 + Size - Width, 0x18348, Width);
  auto Conflict = Loader.loadBuffer(File.buffer());
  ASSERT_FALSE(bool(Conflict));
  EXPECT_NE(
      llvm::toString(Conflict.takeError()).find("conflicting global pointer"),
      std::string::npos);
  std::vector<LoadCandidate> Rows;
  ELFLoader::identify(File.buffer(), Rows);
  ASSERT_EQ(Rows.size(), 1u);
  EXPECT_FALSE(Rows.front().Loadable);
}

TEST_P(MIPSLoader, GlobalPointerRecordsRequireBoundedPayloadsAndImageScope) {
  ELFLoader Loader;
  ELFBytes File(GetParam());
  File.globalPointer(0x18340);
  if (File.Is64) {
    for (bool Group : {false, true}) {
      ELFBytes Scoped = File;
      if (Group)
        Scoped.Bytes[0xb8] = 9; // ODK_GP_GROUP
      else
        Scoped.put(0xc2, 1, 2); // Section-specific ODK_REGINFO.
      for (unsigned Flags : {0x80000000u, 0x80000006u}) {
        Scoped.put(48, Flags, 4);
        auto Image = Loader.loadBuffer(Scoped.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        EXPECT_FALSE(Image->MIPS->EntryGP);
        EXPECT_FALSE(Image->MIPS->PICGP);
      }
    }
  }
  for (unsigned Size : {0u, 7u, 23u, 41u, 255u}) {
    if (File.Is64)
      File.Bytes[0xc1] = Size;
    else
      File.put(84 + 16, Size, 4);
    auto Malformed = Loader.loadBuffer(File.buffer());
    ASSERT_FALSE(bool(Malformed)) << Size;
    llvm::consumeError(Malformed.takeError());
  }
}

TEST(MIPSHistoricalLoader,
     HeaderAndABIRecordsRetainIndependentArchitectureLevel) {
  for (bool Little : {false, true})
    for (MIPSABI ABI : {MIPSABI::O32, MIPSABI::N32, MIPSABI::N64})
      for (unsigned Level : {4, 5})
        for (bool HasABIFlags : {false, true}) {
          const bool Is64 = ABI == MIPSABI::N64;
          ELFBytes File(Is64 ? (Little ? Arch::MIPS64EL : Arch::MIPS64)
                             : (Little ? Arch::MIPS32EL : Arch::MIPS32));
          const uint32_t ABIFlags = ABI == MIPSABI::O32   ? 0x1100
                                    : ABI == MIPSABI::N32 ? 0x20
                                                          : 0;
          File.put(Is64 ? 48 : 36, ((Level - 1) << 28) | ABIFlags, 4);
          if (HasABIFlags) {
            File.abiFlags();
            File.Bytes[0xe2] = Level;
            File.Bytes[0xe3] = 0;
            File.Bytes[0xe4] = File.Bytes[0xe5] = 2;
            File.Bytes[0xe7] = ABI == MIPSABI::O32 ? 6 : 1;
          }
          ELFLoader Loader;
          auto Image = Loader.loadBuffer(File.buffer());
          ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
          EXPECT_EQ(Image->MIPS->ABI, ABI);
          EXPECT_EQ(Image->getPointerSize(), Is64 ? 8u : 4u);
          if (ABI == MIPSABI::O32)
            EXPECT_EQ(Image->Arch,
                      Little ? Arch::MIPS64O32EL : Arch::MIPS64O32);
          EXPECT_EQ(Image->MIPS->HistoricalISA, Level);
          EXPECT_EQ(Image->MIPS->ISARevision, 0);
          if (HasABIFlags) {
            for (unsigned Wrong : {32u, 64u, 9u - Level}) {
              File.Bytes[0xe2] = Wrong;
              auto Bad = Loader.loadBuffer(File.buffer());
              EXPECT_FALSE(bool(Bad));
              if (!Bad)
                llvm::consumeError(Bad.takeError());
            }
          }
        }
}

TEST(MIPSHistoricalLoader, EarlyProfilesKeepWidthFPAndExtensionBoundaries) {
  for (bool Little : {false, true})
    for (unsigned Level : {1u, 2u, 3u})
      for (bool N32 : {false, true}) {
        if (Level < 3 && N32)
          continue;
        const bool WideFile = Level == 3 && !N32;
        ELFBytes File(WideFile ? (Little ? Arch::MIPS64EL : Arch::MIPS64)
                               : (Little ? Arch::MIPS32EL : Arch::MIPS32));
        const uint32_t Flags = ((Level - 1) << 28) | (Level < 3 ? 0x1000u
                                                      : N32     ? 0x20u
                                                                : 0u);
        File.put(WideFile ? 48 : 36, Flags, 4);
        File.abiFlags();
        File.Bytes[0xe2] = Level;
        File.Bytes[0xe3] = 0;
        File.Bytes[0xe4] = File.Bytes[0xe5] = Level < 3 ? 1 : 2;
        File.Bytes[0xe7] = 1;
        ELFLoader Loader;
        auto Image = Loader.loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        EXPECT_EQ(Image->MIPS->HistoricalISA, Level);
        EXPECT_EQ(isMIPS64(Image->Arch), Level == 3);
        EXPECT_EQ(Image->MIPS->hasScalarFP32ABI(Level == 3), Level < 3);
        for (uint32_t Extension : {0x2000000u, 0x4000000u, 0x400u}) {
          File.put(WideFile ? 48 : 36, Flags | Extension, 4);
          auto Invalid = Loader.loadBuffer(File.buffer());
          EXPECT_FALSE(bool(Invalid));
          if (!Invalid)
            llvm::consumeError(Invalid.takeError());
        }
        if (Level < 3) {
          File.put(36, Flags | 0x200, 4);
          File.Bytes[0xe5] = 2;
          File.Bytes[0xe7] = 6;
          auto Invalid = Loader.loadBuffer(File.buffer());
          EXPECT_FALSE(bool(Invalid));
          if (!Invalid)
            llvm::consumeError(Invalid.takeError());
        }
      }
}

TEST_P(MIPSLoader, ProgramABIFlagsAgreeWithHeader) {
  ELFBytes File(GetParam());
  File.abiFlags();
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->MIPS);
  EXPECT_TRUE(Image->MIPS->HasABIFlags);
  EXPECT_EQ(Image->MIPS->FPABI, 3);
}

TEST_P(MIPSLoader, BadSectionDirectoryDoesNotBypassProgramABIFlags) {
  ELFBytes File(GetParam());
  File.abiFlags();
  File.put(File.Is64 ? 40 : 32, File.Bytes.size(), File.Is64 ? 8 : 4);
  File.put(File.Is64 ? 60 : 48, 1, 2);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->MIPS);
  EXPECT_EQ(Image->Arch, GetParam());
  EXPECT_TRUE(Image->MIPS->HasABIFlags);
  EXPECT_EQ(Image->MIPS->FPABI, 3);
  ASSERT_EQ(Image->LoadDiagnostics.size(), 1u);
  EXPECT_EQ(Image->LoadDiagnostics.front().Code, "elf.section_table_invalid");
  File.Bytes[0xe2] = File.Is64 ? 32 : 64;
  auto Invalid = Loader.loadBuffer(File.buffer());
  ASSERT_FALSE(bool(Invalid));
  EXPECT_NE(llvm::toString(Invalid.takeError()).find("MIPS"),
            std::string::npos);
}

TEST_P(MIPSLoader, ScalarFP64ABIRequiresMatchingCPR1Evidence) {
  for (unsigned Size = 0; Size < 4; ++Size) {
    ELFBytes File(GetParam());
    File.abiFlags();
    File.Bytes[0xe5] = Size;
    File.Bytes[0xe7] = File.Is64 ? 1 : 6;
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_EQ(bool(Image), Size == 2);
    if (Image)
      EXPECT_TRUE(Image->MIPS->hasScalarFP64ABI(File.Is64));
    else
      EXPECT_NE(llvm::toString(Image.takeError()).find("CPR1 width"),
                std::string::npos);
    std::vector<LoadCandidate> Candidates;
    ELFLoader::identify(File.buffer(), Candidates);
    ASSERT_EQ(Candidates.size(), 1u);
    EXPECT_EQ(Candidates[0].Loadable, Size == 2);
  }
}

TEST_P(MIPSLoader, ScalarFP32ABIRequiresMatchingCPR1Evidence) {
  if (isMIPS64(GetParam()))
    return;
  for (unsigned Size = 0; Size < 4; ++Size) {
    ELFBytes File(GetParam());
    File.abiFlags();
    File.Bytes[0xe5] = Size;
    File.Bytes[0xe7] = 1;
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_EQ(bool(Image), Size == 1);
    if (Image) {
      EXPECT_TRUE(Image->MIPS->hasScalarFP32ABI(false));
      EXPECT_FALSE(Image->MIPS->hasScalarFP64ABI(false));
    } else
      EXPECT_NE(llvm::toString(Image.takeError()).find("FP32"),
                std::string::npos);
    std::vector<LoadCandidate> Candidates;
    ELFLoader::identify(File.buffer(), Candidates);
    ASSERT_EQ(Candidates.size(), 1u);
    EXPECT_EQ(Candidates[0].Loadable, Size == 1);
  }
}

TEST_P(MIPSLoader, RuntimeSymbolModesAreValidatedWithoutSectionHeaders) {
  for (uint8_t Mode : {uint8_t(0x80), uint8_t(0xf0)}) {
    ELFBytes File(GetParam());
    File.dynamicSymbols(Mode);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_FALSE(bool(Image));
    EXPECT_NE(llvm::toString(Image.takeError()).find("symbol encoding"),
              std::string::npos);
  }
  ELFBytes File(GetParam());
  File.dynamicSymbols(0);
  File.put(0x180 + (File.Is64 ? 8 : 4) * 5, 0, File.Is64 ? 8 : 4);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_FALSE(bool(Image));
  EXPECT_NE(llvm::toString(Image.takeError()).find("bounded size"),
            std::string::npos);
}

TEST_P(MIPSLoader, DSPCapabilityUsesWidthAndEncodingEvidence) {
  for (uint32_t ASE : {1u, 2u, 3u, 0x200u, 0x801u}) {
    ELFBytes File(GetParam());
    File.abiFlags();
    File.put(0xec, ASE, 4);
    if (ASE & 0x800)
      File.put(File.Is64 ? 48 : 36,
               (File.Is64 ? 0x80000000u : 0x70001000u) | 0x02000000, 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    const bool Admitted = ASE == 1 || ASE == 2 || ASE == 3 || ASE == 0x801;
    ASSERT_EQ(bool(Image), Admitted);
    if (Admitted) {
      ASSERT_TRUE(Image->MIPS);
      EXPECT_TRUE(Image->MIPS->HasDSP);
      EXPECT_EQ(Image->MIPS->HasDSPR2, bool(ASE & 2));
    } else {
      llvm::consumeError(Image.takeError());
    }
    std::vector<LoadCandidate> Candidates;
    ELFLoader::identify(File.buffer(), Candidates);
    ASSERT_EQ(Candidates.size(), 1u);
    EXPECT_EQ(Candidates[0].Loadable, Admitted);
  }
}

TEST_P(MIPSLoader, ClassicReleaseIsEstablishedByHeaderAndABIRecord) {
  ELFLoader Loader;
  for (bool N32 : {false, true}) {
    ELFBytes File(GetParam());
    if (N32 && File.Is64)
      continue;
    const bool Wide = File.Is64 || N32;
    const uint32_t ABI = N32 ? 0x20u : File.Is64 ? 0u : 0x1000u;
    for (bool First : {false, true}) {
      const uint32_t Flags = (Wide ? (First ? 6u : 8u) : (First ? 5u : 7u))
                             << 28;
      auto Input = File;
      Input.put(Input.Is64 ? 48 : 36, Flags | ABI, 4);
      auto HeaderOnly = Loader.loadBuffer(Input.buffer());
      ASSERT_TRUE(bool(HeaderOnly)) << llvm::toString(HeaderOnly.takeError());
      EXPECT_EQ(HeaderOnly->MIPS->ISARevision, First ? 1 : 2);
      Input.abiFlags();
      Input.Bytes[0xe2] = Wide ? 64 : 32;
      Input.Bytes[0xe4] = Wide ? 2 : 1;
      for (unsigned Revision : {0u, 1u, 2u, 3u, 4u, 5u, 6u}) {
        SCOPED_TRACE(Revision);
        Input.Bytes[0xe3] = Revision;
        const bool Match =
            First ? Revision == 1
                  : Revision == 2 || Revision == 3 || Revision == 5;
        auto Image = Loader.loadBuffer(Input.buffer());
        std::vector<LoadCandidate> Rows;
        ELFLoader::identify(Input.buffer(), Rows);
        ASSERT_EQ(Rows.size(), 1u);
        EXPECT_EQ(Rows.front().Loadable, Match);
        ASSERT_EQ(bool(Image), Match);
        if (Match) {
          EXPECT_EQ(Image->MIPS->ISARevision, Revision);
          EXPECT_EQ(Image->MIPS->HistoricalISA, 0);
          EXPECT_EQ(isMIPS64(Image->Arch), Wide);
        } else {
          llvm::consumeError(Image.takeError());
        }
      }
    }
  }
}

TEST_P(MIPSLoader, ScalarMicroReleaseUsesTheABIRecord) {
  using namespace llvm::ELF;
  ELFLoader Loader;
  for (bool N32 : {false, true}) {
    ELFBytes File(GetParam());
    if (N32 && File.Is64)
      continue;
    const bool Wide = File.Is64 || N32;
    const uint32_t ABI = N32 ? EF_MIPS_ABI2 : File.Is64 ? 0 : EF_MIPS_ABI_O32;
    File.put(File.Is64 ? 48 : 36,
             (Wide ? EF_MIPS_ARCH_64R2 : EF_MIPS_ARCH_32R2) |
                 EF_MIPS_MICROMIPS | ABI,
             4);
    File.put(24, 0x10101, File.Is64 ? 8 : 4);
    File.abiFlags();
    File.put(0xec, llvm::Mips::AFL_ASE_MICROMIPS, 4);
    File.Bytes[0xe2] = Wide ? 64 : 32;
    File.Bytes[0xe4] = Wide ? 2 : 1;
    for (unsigned Revision : {1u, 2u, 3u, 4u, 5u, 6u}) {
      SCOPED_TRACE(Revision);
      File.Bytes[0xe3] = Revision;
      const bool Match = Revision == 2 || Revision == 3 || Revision == 5;
      auto Image = Loader.loadBuffer(File.buffer());
      std::vector<LoadCandidate> Candidates;
      ELFLoader::identify(File.buffer(), Candidates);
      ASSERT_EQ(Candidates.size(), 1u);
      EXPECT_EQ(Candidates.front().Loadable, Match);
      ASSERT_EQ(bool(Image), Match) << llvm::toString(Image.takeError());
      if (Image) {
        EXPECT_EQ(Image->MIPS->ISARevision, Revision);
        EXPECT_EQ(isMIPS64(Image->Arch), Wide);
        EXPECT_EQ(Image->instructionModeAt(Image->Entry),
                  InstructionMode::MicroMIPS);
      } else {
        llvm::consumeError(Image.takeError());
      }
    }
  }
}

TEST_P(MIPSLoader, MSARequiresRevisionFiveAndFP64VectorEvidence) {
  for (unsigned Variant = 0; Variant != 7; ++Variant) {
    ELFBytes File(GetParam());
    File.abiFlags();
    File.Bytes[0xe3] = Variant == 1 ? 2 : 5;
    File.Bytes[0xe5] = Variant == 2 ? 2 : 3;
    File.Bytes[0xe7] = Variant == 3 ? 3 : 6;
    File.put(0xec, Variant == 4 ? 0 : Variant == 5 ? 0x201 : 0x200, 4);
    if (Variant == 6)
      File.Bytes[0xe3] = 6;
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    const bool Admitted = Variant == 0 && !File.Is64;
    ASSERT_EQ(bool(Image), Admitted);
    if (Image) {
      EXPECT_TRUE(Image->MIPS->HasMSA);
      EXPECT_EQ(Image->MIPS->ISARevision, 5);
    } else {
      llvm::consumeError(Image.takeError());
    }
    std::vector<LoadCandidate> Candidates;
    ELFLoader::identify(File.buffer(), Candidates);
    ASSERT_EQ(Candidates.size(), 1u);
    EXPECT_EQ(Candidates[0].Loadable, Admitted);
  }
}

TEST_P(MIPSLoader, Release6HeaderAndABIFlagsMustAgree) {
  for (bool WithABI : {false, true}) {
    ELFBytes File(GetParam());
    File.put(File.Is64 ? 48 : 36, File.Is64 ? 0xa0000000u : 0x90001000u, 4);
    if (WithABI) {
      File.abiFlags();
      File.Bytes[0xe3] = 6;
    }
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_TRUE(Image->MIPS);
    EXPECT_EQ(Image->MIPS->ISARevision, 6);
    File.abiFlags(); // r2 payload conflicts with the r6 header.
    auto Conflict = Loader.loadBuffer(File.buffer());
    ASSERT_FALSE(bool(Conflict));
    llvm::consumeError(Conflict.takeError());
  }
}

TEST_P(MIPSLoader, MicroRelease6TaggedELFEntryAndABIRecordAgree) {
  ELFBytes File(GetParam());
  File.abiFlags();
  File.put(File.Is64 ? 48 : 36, File.Is64 ? 0xa2000000u : 0x92001000u, 4);
  File.Bytes[0xe3] = 6;
  File.put(0xec, 0x800, 4);
  File.put(24, 0x10101, File.Is64 ? 8 : 4);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->MIPS->ISARevision, 6);
  EXPECT_TRUE(Image->MIPS->HasMicroMIPS);
  EXPECT_EQ(Image->Entry, 0x10100u);
  EXPECT_EQ(Image->instructionModeAt(Image->Entry), InstructionMode::MicroMIPS);
  File.put(0xec, 0, 4);
  auto Conflict = Loader.loadBuffer(File.buffer());
  ASSERT_FALSE(bool(Conflict));
  llvm::consumeError(Conflict.takeError());
}

TEST_P(MIPSLoader, XPAHighWordTransferFlagRequiresRelease6) {
  for (bool R6 : {false, true}) {
    ELFBytes File(GetParam());
    File.abiFlags();
    if (R6) {
      File.put(File.Is64 ? 48 : 36, File.Is64 ? 0xa0000000u : 0x90001000u, 4);
      File.Bytes[0xe3] = 6;
    }
    File.put(0xec, 0x1000, 4); // AFL_ASE_XPA
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_EQ(bool(Image), R6);
    if (!Image)
      llvm::consumeError(Image.takeError());
  }
}

TEST_P(MIPSLoader, DynamicProgramTagsUseTheImageByteOrder) {
  ELFBytes File(GetParam());
  File.dynamicSymbols(0);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto Dynamic = readELFProgramDynamicTable(*Image);
  ASSERT_TRUE(bool(Dynamic)) << llvm::toString(Dynamic.takeError());
  ASSERT_EQ(Dynamic->size(), 3u);
  EXPECT_EQ(Dynamic->front().Tag, 6);
  EXPECT_EQ(Dynamic->front().Value, 0x10200u);
  EXPECT_EQ(Dynamic->back().Tag, 0x70000011);
  EXPECT_EQ(Dynamic->back().Value, 2u);
}

TEST_P(MIPSLoader, GlobalGOTSuffixBindsImportsWithoutPerCellRelocations) {
  ELFBytes File(GetParam());
  File.dynamicGOT();
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  const va_t Slot = 0x10380 + 2 * (File.Is64 ? 8 : 4);
  const auto *Imported = Image->findImportAt(Slot);
  ASSERT_NE(Imported, nullptr);
  EXPECT_EQ(Imported->Name, "fixture_import");
  ASSERT_TRUE(Image->ImportStorageSlots.count(Slot));
  EXPECT_EQ(Image->ImportStorageSlots.at(Slot).Name, "fixture_import");
  // A GOT with a first global index beyond the symbol table is malformed.
  File.put(0x180 + 15 * (File.Is64 ? 8 : 4), 3, File.Is64 ? 8 : 4);
  auto Invalid = Loader.loadBuffer(File.buffer());
  ASSERT_FALSE(bool(Invalid));
  const auto Message = llvm::toString(Invalid.takeError());
  EXPECT_NE(Message.find("inconsistent"), std::string::npos);
  EXPECT_EQ(llvm::toString(Loader.validateBuffer(File.buffer())), Message);
}

TEST_P(MIPSLoader, GlobalGOTObjectUsesTheDynamicSymbolBinding) {
  using namespace llvm::ELF;
  ELFBytes File(GetParam());
  File.dynamicGOT();
  const unsigned Width = File.Is64 ? 8 : 4;
  const size_t Symbol = 0x300 + (File.Is64 ? 24 : 16);
  const va_t Slot = 0x10380 + 2 * Width;
  ELFLoader Loader;
  for (bool N32 : {false, true}) {
    if (N32 && File.Is64)
      continue;
    if (N32)
      File.put(36, 0x80000020, 4); // MIPS64r2, ELFCLASS32, ABI2.
    for (auto Binding : {STB_GLOBAL, STB_WEAK}) {
      SCOPED_TRACE(N32);
      SCOPED_TRACE(Binding);
      File.Bytes[Symbol + (File.Is64 ? 4 : 12)] = (Binding << 4) | STT_OBJECT;
      ASSERT_EQ(llvm::toString(Loader.validateBuffer(File.buffer())), "");
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      EXPECT_EQ(isMIPSN32(Image->Arch), N32);
      EXPECT_EQ(Image->getPointerSize(), Width);
      const auto Objects = collectDataSymbolBindings(*Image);
      ASSERT_EQ(Objects.size(), 1u);
      ASSERT_TRUE(Objects.contains(Slot));
      const auto &Object = Objects.at(Slot);
      EXPECT_EQ(Object.Name, "fixture_import");
      EXPECT_EQ(Object.Weak, Binding == STB_WEAK);
      EXPECT_FALSE(Object.Definition);
      EXPECT_FALSE(Object.Immutable);
      EXPECT_EQ(Object.Addend, 0);
      EXPECT_EQ(Image->findImportAt(Slot), nullptr);
      EXPECT_FALSE(Image->ImportStorageSlots.contains(Slot));
      EXPECT_FALSE(Image->DataPtrRelocSlots.contains(Slot));
      EXPECT_FALSE(Image->CodePtrRelocSlots.contains(Slot));
    }
  }
}

TEST_P(MIPSLoader, GlobalGOTRejectsSymbolsWithoutAnExternalObjectAddress) {
  using namespace llvm::ELF;
  ELFBytes File(GetParam());
  File.dynamicGOT();
  const size_t Info = 0x300 + (File.Is64 ? 24 + 4 : 16 + 12);
  ELFLoader Loader;
  for (auto Type : {STT_TLS, STT_GNU_IFUNC}) {
    File.Bytes[Info] = (STB_GLOBAL << 4) | Type;
    EXPECT_NE(llvm::toString(Loader.validateBuffer(File.buffer()))
                  .find("unsupported imported symbol type"),
              std::string::npos);
  }
  File.Bytes[Info] = (STB_LOCAL << 4) | STT_OBJECT;
  EXPECT_NE(llvm::toString(Loader.validateBuffer(File.buffer()))
                .find("invalid external object binding"),
            std::string::npos);
  File.Bytes[Info] = (STB_WEAK << 4) | STT_OBJECT;
  File.Bytes[Info + 1] = STV_HIDDEN;
  EXPECT_NE(llvm::toString(Loader.validateBuffer(File.buffer()))
                .find("invalid external object binding"),
            std::string::npos);
}

TEST_P(MIPSLoader, Packed64RelocationsAreRejectedExplicitly) {
  if (!isMIPS64(GetParam()))
    return;
  ELFBytes File(GetParam());
  File.dynamicGOT();
  // Runtime RELA metadata, without any section headers. r_info has a
  // target-order symbol word followed by ssym, type3, type2, type1 bytes.
  const std::pair<uint64_t, uint64_t> Extra[] = {
      {7, 0x103a0}, {8, 24}, {9, 24}, {0, 0}};
  for (unsigned I = 0; I < 4; ++I) {
    File.put(0x200 + 16 * I, Extra[I].first, 8);
    File.put(0x208 + 16 * I, Extra[I].second, 8);
  }
  File.put(120 + 32, 12 * 16, 8);
  File.put(120 + 40, 12 * 16, 8);
  File.put(0x3a0, 0x10380, 8);
  File.Bytes[0x3ae] = 18; // type2 = R_MIPS_64
  File.Bytes[0x3af] = 3;  // type1 = R_MIPS_REL32
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_FALSE(bool(Image));
  EXPECT_NE(llvm::toString(Image.takeError()).find("packed MIPS64"),
            std::string::npos);
}

void encodeSymbolPointer(ELFBytes &File, unsigned Binding,
                         unsigned Type = llvm::ELF::STT_OBJECT) {
  using namespace llvm::ELF;
  File.runtimeRelocation(R_MIPS_REL32, false);
  if (File.Is64)
    File.Bytes[0x3ae] = R_MIPS_64;
  File.Bytes[0x300 + (File.Is64 ? 24 + 4 : 16 + 12)] = (Binding << 4) | Type;
}

TEST_P(MIPSLoader, SharedDefinitionsUseLookupForGOTAndPointerInitializers) {
  using namespace llvm::ELF;
  for (bool N32 : {false, true}) {
    for (auto Type : {STT_OBJECT, STT_FUNC}) {
      for (auto Binding : {STB_GLOBAL, STB_WEAK}) {
        ELFBytes File(GetParam());
        if (File.Is64 && N32)
          continue;
        SCOPED_TRACE(N32);
        SCOPED_TRACE(Type);
        SCOPED_TRACE(Binding);
        encodeSymbolPointer(File, Binding, Type);
        File.put(16, ET_DYN, 2);
        if (N32)
          File.put(36, 0x80000020, 4);
        const size_t Sym = 0x300 + (File.Is64 ? 24 : 16);
        const unsigned Width = File.Is64 ? 8 : 4;
        const va_t Target = Type == STT_FUNC ? 0x10100 : 0x103d0;
        const va_t Slot = 0x10380 + 2 * Width;
        constexpr va_t Field = 0x103c0;
        File.put(Sym + (File.Is64 ? 6 : 14), 1, 2);
        File.put(Sym + (File.Is64 ? 8 : 4), Target, Width);
        File.put(Slot - 0x10000, Target, Width);
        const int Addend = Type == STT_OBJECT ? -4 : 0;
        File.put(Field - 0x10000, Addend, Width);
        ELFLoader Loader;
        ASSERT_EQ(llvm::toString(Loader.validateBuffer(File.buffer())), "");
        auto Image = Loader.loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        for (va_t Address : {Slot, Field}) {
          EXPECT_FALSE(Image->CodePtrRelocSlots.contains(Address));
          EXPECT_FALSE(Image->DataPtrRelocSlots.contains(Address));
          EXPECT_EQ(Image->findImportAt(Address), nullptr);
        }
        const auto Objects = collectDataSymbolBindings(*Image);
        if (Type == STT_FUNC) {
          EXPECT_TRUE(Objects.empty());
          EXPECT_FALSE(collectPointerVariableCallees(*Image).contains(Field));
        } else {
          for (va_t Address : {Slot, Field}) {
            ASSERT_TRUE(Objects.contains(Address));
            const auto &Object = Objects.at(Address);
            EXPECT_EQ(Object.Name, "fixture_import");
            EXPECT_FALSE(Object.Definition);
            EXPECT_FALSE(Object.Weak); // Even a weak definition is present.
            EXPECT_EQ(Object.Addend, Address == Slot ? 0 : Addend);
          }
        }
      }
    }
  }
}

TEST_P(MIPSLoader, LocallyBoundPrimaryGOTStillNamesTheImageDefinition) {
  using namespace llvm::ELF;
  struct Link {
    unsigned Type, Visibility;
    uint64_t Tag, Flags;
  };
  for (const auto &L : {Link{ET_EXEC, STV_DEFAULT, DT_NULL, 0},
                        Link{ET_DYN, STV_PROTECTED, DT_NULL, 0},
                        Link{ET_DYN, STV_HIDDEN, DT_NULL, 0},
                        Link{ET_DYN, STV_DEFAULT, DT_SYMBOLIC, 0},
                        Link{ET_DYN, STV_DEFAULT, DT_FLAGS, DF_SYMBOLIC},
                        Link{ET_DYN, STV_DEFAULT, DT_FLAGS_1, DF_1_PIE}}) {
    SCOPED_TRACE(L.Type);
    SCOPED_TRACE(L.Visibility);
    SCOPED_TRACE(L.Tag);
    ELFBytes File(GetParam());
    File.dynamicGOT();
    const unsigned Width = File.Is64 ? 8 : 4;
    const size_t Sym = 0x300 + (File.Is64 ? 24 : 16);
    const va_t Slot = 0x10380 + 2 * Width;
    File.put(16, L.Type, 2);
    File.put(Sym + (File.Is64 ? 5 : 13), L.Visibility, 1);
    File.put(Sym + (File.Is64 ? 6 : 14), 1, 2);
    File.put(Sym + (File.Is64 ? 8 : 4), 0x10100, Width);
    File.put(Slot - 0x10000, 0x10100, Width);
    if (L.Tag != DT_NULL) {
      const size_t Dynamic = File.Is64 ? 120 : 84;
      File.put(0x180 + 16 * Width, L.Tag, Width);
      File.put(0x180 + 17 * Width, L.Flags, Width);
      File.put(Dynamic + (File.Is64 ? 32 : 16), 20 * Width, Width);
      File.put(Dynamic + (File.Is64 ? 40 : 20), 20 * Width, Width);
    }
    auto Image = ELFLoader().loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_TRUE(Image->CodePtrRelocSlots.contains(Slot));
    EXPECT_EQ(Image->findImportAt(Slot), nullptr);
  }
}

TEST_P(MIPSLoader, RuntimeObjectPointerRetainsItsOriginalSignedAddend) {
  using namespace llvm::ELF;
  ELFLoader Loader;
  for (bool N32 : {false, true}) {
    for (auto Binding : {STB_GLOBAL, STB_WEAK}) {
      ELFBytes File(GetParam());
      if (File.Is64 && N32)
        continue;
      encodeSymbolPointer(File, Binding);
      if (N32)
        File.put(36, 0x80000020, 4);
      const unsigned Width = File.Is64 ? 8 : 4;
      const va_t GOT = 0x10380 + 2 * Width;
      for (const int64_t Addend : {0, 8, -8}) {
        // Packed fields can start between naturally aligned words.
        const va_t Field = Addend < 0 ? 0x103c1 : 0x103c0;
        File.put(0x3a0, Field, Width);
        File.put(Field - 0x10000, Addend, Width);
        ASSERT_EQ(llvm::toString(Loader.validateBuffer(File.buffer())), "");
        auto Image = Loader.loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        EXPECT_EQ(isMIPSN32(Image->Arch), N32);
        // A later store to this writable C variable must not change its
        // relocation's initializer.
        const std::array<uint8_t, 8> NewContents = {42};
        ASSERT_TRUE(Image->writeVA(Field, NewContents.data(), Width));
        const auto Objects = collectDataSymbolBindings(*Image);
        ASSERT_EQ(Objects.size(), 2u);
        ASSERT_TRUE(Objects.contains(GOT));
        ASSERT_TRUE(Objects.contains(Field));
        const auto &Pointer = Objects.at(Field);
        EXPECT_EQ(Objects.at(GOT).Addend, 0);
        EXPECT_EQ(Pointer.Name, "fixture_import");
        EXPECT_EQ(Pointer.Addend, Addend);
        EXPECT_EQ(Pointer.Weak, Binding == STB_WEAK);
        EXPECT_FALSE(Pointer.Immutable);
        EXPECT_FALSE(Pointer.Definition);
        EXPECT_EQ(Image->findImportAt(Field), nullptr);
        EXPECT_FALSE(Image->DataPtrRelocSlots.contains(Field));
        EXPECT_FALSE(Image->CodePtrRelocSlots.contains(Field));
      }
    }
  }
}

TEST_P(MIPSLoader, RuntimeFunctionPointerUsesTheOriginalBindingAndAddend) {
  using namespace llvm::ELF;
  constexpr va_t Field = 0x103c0;
  ELFLoader Loader;
  for (bool N32 : {false, true}) {
    for (auto Binding : {STB_GLOBAL, STB_WEAK}) {
      ELFBytes File(GetParam());
      if (File.Is64 && N32)
        continue;
      encodeSymbolPointer(File, Binding, STT_FUNC);
      if (N32)
        File.put(36, 0x80000020, 4);
      const unsigned Width = File.Is64 ? 8 : 4;
      for (int Addend : {0, 4, -4}) {
        SCOPED_TRACE(::testing::Message()
                     << N32 << ' ' << Binding << ' ' << Addend);
        File.put(0x3c0, uint64_t(Addend), Width);
        ASSERT_EQ(llvm::toString(Loader.validateBuffer(File.buffer())), "");
        auto Image = Loader.loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        ASSERT_NE(Image->findImportAt(0x10380 + 2 * Width), nullptr);
        EXPECT_EQ(Image->findImportAt(Field), nullptr);
        EXPECT_FALSE(Image->ImportStorageSlots.contains(Field));
        EXPECT_FALSE(Image->CodePtrRelocSlots.contains(Field));
        EXPECT_FALSE(collectDataSymbolBindings(*Image).contains(Field));
        const std::array<uint8_t, 8> NewContents = {uint8_t(Addend == 0)};
        ASSERT_TRUE(Image->writeVA(Field, NewContents.data(), Width));
        const auto Pointers = collectExternalFunctionPointers(*Image);
        if (Binding == STB_GLOBAL && Addend == 0) {
          ASSERT_TRUE(Pointers.contains(Field));
          EXPECT_EQ(Pointers.at(Field), "fixture_import");
          const auto Callees = collectPointerVariableCallees(*Image);
          ASSERT_TRUE(Callees.contains(Field));
          EXPECT_EQ(Callees.at(Field).ImportName, "fixture_import");
        } else {
          EXPECT_FALSE(Pointers.contains(Field));
        }
      }
    }
  }
}

TEST_P(MIPSLoader, RuntimeFunctionPointerRequiresAnExternalBinding) {
  using namespace llvm::ELF;
  ELFLoader Loader;
  ELFBytes File(GetParam());
  const size_t Symbol = 0x300 + (File.Is64 ? 24 : 16);
  const auto Reject = [&] {
    EXPECT_NE(llvm::toString(Loader.validateBuffer(File.buffer()))
                  .find("invalid MIPS external function pointer binding"),
              std::string::npos);
  };
  encodeSymbolPointer(File, STB_LOCAL, STT_FUNC);
  Reject();
  encodeSymbolPointer(File, STB_GLOBAL, STT_FUNC);
  File.Bytes[Symbol + (File.Is64 ? 5 : 13)] = STV_HIDDEN;
  Reject();
  File.Bytes[Symbol + (File.Is64 ? 5 : 13)] = STV_DEFAULT;
  File.put(Symbol, 0, 4);
  Reject();
}

TEST_P(MIPSLoader, RuntimeObjectPointerRequiresItsOwnStorageAndPrimaryBinding) {
  using namespace llvm::ELF;
  ELFBytes File(GetParam());
  encodeSymbolPointer(File, STB_GLOBAL);
  const unsigned Width = File.Is64 ? 8 : 4;
  ELFLoader Loader;
  const auto Reject = [&](llvm::StringRef Reason) {
    auto Error = Loader.validateBuffer(File.buffer());
    ASSERT_TRUE(bool(Error));
    EXPECT_NE(llvm::toString(std::move(Error)).find(Reason.str()),
              std::string::npos);
  };
  File.put(0x180 + 15 * Width, 2, Width);
  Reject("no primary GOT binding");
  File.put(0x180 + 15 * Width, 1, Width);
  for (va_t Slot : {0x10100, 0x103ff}) {
    File.put(0x3a0, Slot, Width);
    Reject("symbol pointer storage");
  }
  File.put(0x3a0, 0x10380 - 1, Width);
  Reject("overlaps the primary GOT");
  File.put(0x3a0, 0x103c0, Width);
  // A second REL record writes an overlapping word even if the referenced
  // symbol and the operation are identical.
  File.put(0x180 + 19 * Width, 4 * Width, Width);
  std::copy_n(File.Bytes.begin() + 0x3a0, 2 * Width,
              File.Bytes.begin() + 0x3a0 + 2 * Width);
  File.put(0x3a0 + 2 * Width, 0x103c1, Width);
  Reject("overlapping MIPS runtime symbol pointer writes");
}

TEST_P(MIPSLoader, RuntimeRelocationsCannotSilentlyKeepUnresolvedAddends) {
  for (unsigned Type : {2u, 3u, 18u, 38u, 127u}) {
    for (bool HiddenBySections : {false, true}) {
      SCOPED_TRACE(Type);
      SCOPED_TRACE(HiddenBySections);
      ELFBytes File(GetParam());
      File.runtimeRelocation(Type, true);
      if (HiddenBySections) {
        // PT_DYNAMIC still names the relocation even when the only section
        // header left in the file is SHT_NULL.
        File.Bytes.resize(File.Is64 ? 0x440 : 0x428);
        File.put(File.Is64 ? 40 : 32, 0x400, File.Is64 ? 8 : 4);
        File.put(File.Is64 ? 60 : 48, 1, 2);
      }
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_FALSE(bool(Image));
      EXPECT_NE(
          llvm::toString(Image.takeError()).find("MIPS runtime relocation"),
          std::string::npos);
    }
  }
}

TEST_P(MIPSLoader, LocalTLSModuleIDIsAnUnresolvedRuntimeWrite) {
  ELFBytes File(GetParam());
  const unsigned Width = File.Is64 ? 8 : 4;
  const unsigned Type = File.Is64 ? llvm::ELF::R_MIPS_TLS_DTPMOD64
                                  : llvm::ELF::R_MIPS_TLS_DTPMOD32;
  File.runtimeRelocation(Type, false);
  if (File.Is64)
    File.put(0x3a8, 0, 4);
  else
    File.put(0x3a4, Type, 4);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(llvm::any_of(Image->Relocations, [&](const auto &R) {
    return R.Address == 0x103c0 && R.Type == Type && !R.SymbolIndex;
  }));
  EXPECT_FALSE(Image->DataPtrRelocSlots.contains(0x103c0));
  EXPECT_FALSE(Image->CodePtrRelocSlots.contains(0x103c0));
  EXPECT_EQ(Image->findImportAt(0x103c0), nullptr);

  for (unsigned Address : {0x10100u, 0x10381u, 0x10380u, 0x10400u}) {
    SCOPED_TRACE(Address);
    File.put(0x3a0, Address, Width);
    auto E = Loader.validateBuffer(File.buffer());
    ASSERT_TRUE(bool(E));
    EXPECT_NE(llvm::toString(std::move(E)).find("TLS slot"), std::string::npos);
  }
}

TEST_P(MIPSLoader, SymbolicTLSRelocationsKeepTheirRuntimeIdentity) {
  using namespace llvm::ELF;
  const ELFBytes Base(GetParam());
  const bool Is64 = Base.Is64;
  const unsigned Width = Is64 ? 8 : 4;
  for (unsigned Type : {Is64 ? R_MIPS_TLS_DTPMOD64 : R_MIPS_TLS_DTPMOD32,
                        Is64 ? R_MIPS_TLS_DTPREL64 : R_MIPS_TLS_DTPREL32,
                        Is64 ? R_MIPS_TLS_TPREL64 : R_MIPS_TLS_TPREL32}) {
    SCOPED_TRACE(Type);
    auto File = Base;
    File.runtimeRelocation(Type, false);
    // No global address cells. The TLS symbol only names a runtime write.
    File.put(0x180 + 15 * Width, 2, Width);
    const size_t Info = 0x300 + (Is64 ? 24 + 4 : 16 + 12);
    File.Bytes[Info] = (STB_GLOBAL << 4) | STT_TLS;
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_TRUE(llvm::any_of(Image->Relocations, [&](const auto &R) {
      return R.Address == 0x103c0 && R.Type == Type && R.SymbolIndex == 1 &&
             R.SymbolName == "fixture_import";
    }));
    EXPECT_FALSE(Image->DataPtrRelocSlots.contains(0x103c0));
    EXPECT_FALSE(Image->CodePtrRelocSlots.contains(0x103c0));
    EXPECT_EQ(Image->findImportAt(0x103c0), nullptr);

    File.Bytes[Info] = (STB_GLOBAL << 4) | STT_FUNC;
    auto Error = Loader.validateBuffer(File.buffer());
    ASSERT_TRUE(bool(Error));
    EXPECT_NE(llvm::toString(std::move(Error)).find("symbol for TLS"),
              std::string::npos);
  }
}

TEST_P(MIPSLoader, GOTMayEndInTheZeroFilledLoadTailButNotOutsideTheMapping) {
  ELFBytes File(GetParam());
  File.dynamicGOT();
  const unsigned Width = File.Is64 ? 8 : 4;
  const size_t DataHeader = File.Is64 ? 176 : 116;
  const size_t FileSizeField = DataHeader + (File.Is64 ? 32 : 16);
  const size_t MemorySizeField = DataHeader + (File.Is64 ? 40 : 20);
  // The final GOT cell has a file-backed prefix and a zero-filled suffix,
  // as in the sectionless Archer C7 ubus executable.
  File.put(FileSizeField, 0x80 + 3 * Width - 3, Width);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_NE(Image->findImportAt(0x10380 + 2 * Width), nullptr);
  File.put(MemorySizeField, 0x80 + 3 * Width - 1, Width);
  auto Invalid = Loader.loadBuffer(File.buffer());
  ASSERT_FALSE(bool(Invalid));
  EXPECT_NE(llvm::toString(Invalid.takeError()).find("not mapped"),
            std::string::npos);
}

TEST_P(MIPSLoader, CompletePLTVeneerNamesOnlyItsBoundImportSlot) {
  ELFBytes File(GetParam());
  File.put(0x100, 0x3c0f0001, 4); // lui r15,1
  File.put(0x104, File.Is64 ? 0xddf90118 : 0x8df90118, 4);
  File.put(0x108, 0x03200008, 4); // jr t9
  File.put(0x10c, File.Is64 ? 0x65f80118 : 0x25f80118, 4);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  Import Imported;
  Imported.Name = "fixture_import";
  Imported.IATAddr = 0x10118;
  Image->Imports.push_back(std::move(Imported));
  const auto *Found = Image->findImportAt(0x10100);
  ASSERT_NE(Found, nullptr);
  EXPECT_EQ(Found->Name, "fixture_import");
  EXPECT_EQ(Image->findImportAt(0x10104), nullptr);
  // A changed delay slot no longer states the PLT contract.
  Image->Segments[0].Data[0x10c] ^= 1;
  EXPECT_EQ(Image->findImportAt(0x10100), nullptr);
}

TEST(MIPSMixedWidthLoader, ELF32ImportSlotRequiresWordTransfers) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL}) {
    for (uint32_t Flags : {0x80000020u, 0x20001000u}) {
      // MIPS64r2 n32 and MIPS III o32 both carry ELF32 pointers.
      for (bool Word : {true, false}) {
        SCOPED_TRACE(::testing::Message() << Flags << " word=" << Word);
        ELFBytes File(Target);
        File.put(36, Flags, 4);
        File.put(0x100, 0x3c0f0001, 4);
        File.put(0x104, Word ? 0x8df90118 : 0xddf90118, 4);
        File.put(0x108, 0x03200008, 4);
        File.put(0x10c, Word ? 0x25f80118 : 0x65f80118, 4);
        ELFLoader Loader;
        auto Image = Loader.loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        ASSERT_TRUE(hasMIPS32BitAddressIn64BitGPR(Image->Arch));
        Import Imported;
        Imported.Name = "record_label";
        Imported.IATAddr = 0x10118;
        Image->Imports.push_back(std::move(Imported));
        const auto *Found = Image->findImportAt(0x10100);
        if (Word) {
          ASSERT_NE(Found, nullptr);
          EXPECT_EQ(Found->Name, "record_label");
        } else {
          EXPECT_EQ(Found, nullptr);
        }
      }
    }
  }
}

TEST_P(MIPSLoader, RejectsConflictingOrUnsupportedProfilesInBothEntrypoints) {
  const auto Reject = [&](ELFBytes &File, llvm::StringRef Expected) {
    SCOPED_TRACE(Expected.str());
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_FALSE(bool(Image));
    const std::string Error = llvm::toString(Image.takeError());
    EXPECT_NE(Error.find(Expected.str()), std::string::npos) << Error;
    EXPECT_EQ(llvm::toString(Loader.validateBuffer(File.buffer())), Error);
    std::vector<LoadCandidate> Rows;
    ELFLoader::identify(File.buffer(), Rows);
    ASSERT_EQ(Rows.size(), 1u);
    EXPECT_FALSE(Rows[0].Loadable);
    EXPECT_NE(Rows[0].Reason.find(Expected.str()), std::string::npos)
        << Rows[0].Reason;
  };
  for (const auto &[Bits, Reason] :
       std::array<std::pair<uint32_t, const char *>, 4>{
           {{0x20, "n32"},
            {0x06000000, "MIPS16"},
            {0x04000000, "MIPS16"},
            {0x00000100, "ABI"}}}) {
    ELFBytes File(GetParam());
    if (Bits == 0x04000000 && !File.Is64)
      continue; // MIPS16/o32 has separate admission and occurrence tests.
    File.put(File.Is64 ? 48 : 36, (File.Is64 ? 0x80000000 : 0x70001000) | Bits,
             4);
    Reject(File, Reason);
  }
  ELFBytes ClassConflict(GetParam());
  ClassConflict.put(ClassConflict.Is64 ? 48 : 36,
                    ClassConflict.Is64 ? 0x70000000 : 0x80001000, 4);
  Reject(ClassConflict, "matching");
  ELFBytes Metadata(GetParam());
  Metadata.abiFlags();
  Metadata.Bytes[0xe4] = Metadata.Is64 ? 1 : 2;
  Reject(Metadata, "conflict");
  ELFBytes Truncated(GetParam());
  Truncated.abiFlags();
  Truncated.Bytes.resize(0xf0);
  Reject(Truncated, "malformed .MIPS.abiflags");
  ELFBytes Relocatable(GetParam());
  Relocatable.put(16, 1, 2);
  Reject(Relocatable, "linked");
}

TEST(MicroMIPSLoader, MixedRuntimeSymbolsRetainExactModeAndBoundedRanges) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL}) {
    ELFBytes File(Target);
    File.dynamicSymbols(0x80);
    File.put(36, 0x72001000, 4);
    File.put(0x214, 0x10108, 4); // Even st_value; st_other owns the mode.
    File.put(0x218, 6, 4);
    File.put(0x21c, 0x12, 1); // STT_FUNC, global
    File.put(0x21e, 1, 2);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->Mode, InstructionMode::MixedMIPS);
    EXPECT_EQ(Image->instructionModeAt(0x10100), InstructionMode::MIPSClassic);
    EXPECT_EQ(Image->instructionModeAt(0x10108), InstructionMode::MicroMIPS);
    EXPECT_EQ(Image->instructionModeAt(0x1010c), InstructionMode::MicroMIPS);
    EXPECT_FALSE(Image->instructionModeAt(0x1010e));
    EXPECT_EQ(Image->instructionModeAt(0x1010e, InstructionMode::MicroMIPS),
              InstructionMode::MicroMIPS);
    EXPECT_FALSE(
        Image->instructionModeAt(0x10108, InstructionMode::MIPSClassic));
    EXPECT_FALSE(Image->instructionModeAt(0x10100, InstructionMode::MicroMIPS));
    EXPECT_TRUE(Image->isFunctionEntryCandidateAt(0x1010a));
    EXPECT_FALSE(Image->isFunctionEntryCandidateAt(0x1010e));
    File.put(24, 0x10109, 4);
    auto Tagged = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Tagged)) << llvm::toString(Tagged.takeError());
    EXPECT_EQ(Tagged->Entry, 0x10108u);
    File.put(24, 0x10108, 4); // Header says classic, symbol says micro.
    auto Conflict = Loader.loadBuffer(File.buffer());
    ASSERT_FALSE(bool(Conflict));
    EXPECT_NE(llvm::toString(Conflict.takeError()).find("conflicting"),
              std::string::npos);
  }
}

TEST(MIPS16Loader, HeaderSymbolsAndABIFlagsRetainTheMIPS16Family) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL}) {
    ELFBytes File(Target);
    File.dynamicSymbols(
        0xf0); // Includes the microMIPS bit, but denotes MIPS16.
    File.put(36, 0x74001000, 4);
    File.put(0x214, 0x10108, 4);
    File.put(0x218, 6, 4);
    File.put(0x21c, 0x12, 1);
    File.put(0x21e, 1, 2);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_TRUE(Image->MIPS);
    EXPECT_TRUE(Image->MIPS->HasMIPS16);
    EXPECT_FALSE(Image->MIPS->HasMicroMIPS);
    EXPECT_EQ(Image->instructionModeAt(0x10100), InstructionMode::MIPSClassic);
    EXPECT_EQ(Image->instructionModeAt(0x10108), InstructionMode::MIPS16);
    EXPECT_EQ(Image->instructionModeAt(0x1010c), InstructionMode::MIPS16);
    EXPECT_FALSE(Image->instructionModeAt(0x1010e));
    EXPECT_FALSE(Image->instructionModeAt(0x10108, InstructionMode::MicroMIPS));
    File.put(24, 0x10109, 4);
    auto Tagged = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Tagged)) << llvm::toString(Tagged.takeError());
    EXPECT_EQ(Tagged->Entry, 0x10108u);
    for (uint32_t Flags : {0x70001000u, 0x72001000u, 0x76001000u}) {
      File.put(36, Flags, 4);
      auto Bad = Loader.loadBuffer(File.buffer());
      ASSERT_FALSE(bool(Bad));
      llvm::consumeError(Bad.takeError());
    }
    ELFBytes ABI(Target);
    ABI.abiFlags();
    ABI.put(36, 0x74001000, 4);
    ABI.put(24, 0x10101, 4);
    ABI.put(0xec, 0x400, 4); // AFL_ASE_MIPS16
    auto Matched = Loader.loadBuffer(ABI.buffer());
    ASSERT_TRUE(bool(Matched)) << llvm::toString(Matched.takeError());
    for (uint32_t ASE : {0u, 0x800u, 0xc00u, 0x401u, 0x600u}) {
      ABI.put(0xec, ASE, 4);
      auto Bad = Loader.loadBuffer(ABI.buffer());
      ASSERT_FALSE(bool(Bad));
      llvm::consumeError(Bad.takeError());
    }
  }
}

TEST(MIPS16Loader, ReleaseOneAdmitsTheBaseASEAndChecksItsABIRecord) {
  using namespace llvm::ELF;
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL}) {
    ELFBytes File(Target);
    const uint32_t Flags =
        EF_MIPS_ARCH_32 | EF_MIPS_ARCH_ASE_M16 | EF_MIPS_ABI_O32;
    File.put(36, Flags, 4);
    File.put(24, 0x10101, 4);
    ELFLoader Loader;
    auto Header = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Header)) << llvm::toString(Header.takeError());
    EXPECT_EQ(Header->MIPS->ISARevision, 1);
    EXPECT_EQ(Header->instructionModeAt(0x10100), InstructionMode::MIPS16);
    ELFBytes Wide(Target);
    Wide.put(36,
             EF_MIPS_ARCH_64 | EF_MIPS_32BITMODE | EF_MIPS_ABI_O32 |
                 EF_MIPS_ARCH_ASE_M16,
             4);
    auto WideImage = Loader.loadBuffer(Wide.buffer());
    EXPECT_FALSE(bool(WideImage));
    llvm::consumeError(WideImage.takeError());
    File.abiFlags();
    File.Bytes[0xe3] = 1;
    for (uint32_t ASE : {0x400u, 0u, 0x4400u, 0xc00u, 0x401u}) {
      File.put(0xec, ASE, 4);
      auto Img = Loader.loadBuffer(File.buffer());
      if (ASE == llvm::Mips::AFL_ASE_MIPS16) {
        ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
        EXPECT_EQ(Img->MIPS->ISARevision, 1);
        EXPECT_TRUE(Img->MIPS->HasMIPS16);
      } else {
        EXPECT_FALSE(bool(Img));
        llvm::consumeError(Img.takeError());
      }
    }
  }
}

TEST(MIPS16Loader, E2RequiresMatchingExplicitABIRecords) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL}) {
    ELFBytes F(Target);
    F.abiFlags();
    F.put(36, 0x74001000, 4);
    F.put(24, 0x10101, 4);
    ELFLoader L;
    for (uint32_t ASE :
         {0x400u, 0x4400u, 0x4440u, 0x440u, 0x4000u, 0x4800u, 0x4401u}) {
      F.put(0xec, ASE, 4);
      auto I = L.loadBuffer(F.buffer());
      const bool Valid = ASE == 0x400 || ASE == 0x4400 || ASE == 0x4440;
      ASSERT_EQ(bool(I), Valid);
      if (I)
        EXPECT_EQ(I->MIPS->HasMIPS16E2, bool(ASE & 0x4000));
      else
        llvm::consumeError(I.takeError());
    }
    F.put(0xec, 0x4400, 4);
    // Add a second program record with conflicting e2 evidence.
    F.put(44, 3, 2);
    F.put(116, 0x70000003, 4);
    F.put(120, 0xc0, 4);
    F.put(132, 24, 4);
    std::copy_n(F.Bytes.begin() + 0xe0, 24, F.Bytes.begin() + 0xc0);
    F.put(0xcc, 0x400, 4);
    auto Bad = L.loadBuffer(F.buffer());
    ASSERT_FALSE(bool(Bad));
    EXPECT_NE(llvm::toString(Bad.takeError()).find("conflicting"),
              std::string::npos);
  }
}

TEST(MIPS16Loader, DefinedGOTFunctionsSerializeTagsWithoutTaggingData) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL})
    for (bool Function : {false, true}) {
      ELFBytes File(Target);
      File.dynamicGOT();
      File.put(36, 0x74001000, 4);
      File.put(0x314, 0x10108, 4);
      File.put(0x318, 4, 4);
      File.put(0x31c, Function ? 0x12 : 0x11, 1);
      File.put(0x31d, Function ? 0xf0 : 0, 1);
      File.put(0x31e, 1, 2);
      File.put(0x388, Function ? 0x10109 : 0x10108, 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const auto Pointers = Image->readPtrArray(0x10388, 1);
      ASSERT_EQ(Pointers.size(), 1u);
      EXPECT_EQ(Pointers.front(), Function ? 0x10109u : 0x10108u);
      File.put(0x388, Function ? 0x10108 : 0x10109, 4);
      auto Bad = Loader.loadBuffer(File.buffer());
      ASSERT_FALSE(bool(Bad));
      llvm::consumeError(Bad.takeError());
    }
}

TEST(MicroMIPSLoader, DefinedGOTFunctionsUseCallableTagsButDataDoesNot) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL}) {
    for (bool Function : {false, true}) {
      SCOPED_TRACE(Function);
      ELFBytes File(Target);
      File.dynamicGOT();
      File.put(36, 0x72001000, 4);
      File.put(0x314, 0x10108, 4); // Even symbol value.
      File.put(0x318, 4, 4);
      File.put(0x31c, Function ? 0x12 : 0x11, 1); // STT_FUNC / STT_OBJECT
      File.put(0x31d, Function ? 0x80 : 0, 1);
      File.put(0x31e, 1, 2);
      File.put(0x388, Function ? 0x10109 : 0x10108, 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const auto Pointers = Image->readPtrArray(0x10388, 1);
      ASSERT_EQ(Pointers.size(), 1u);
      EXPECT_EQ(Pointers.front(), Function ? 0x10109u : 0x10108u);
      File.put(0x388, Function ? 0x10108 : 0x10109, 4);
      auto Invalid = Loader.loadBuffer(File.buffer());
      ASSERT_FALSE(bool(Invalid));
      EXPECT_NE(llvm::toString(Invalid.takeError()).find("symbol resolution"),
                std::string::npos);
    }
  }
}

TEST(MicroMIPSLoader, HeaderAndABIFlagsMustAgreeAboutEncodingCapability) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL}) {
    ELFBytes File(Target);
    File.abiFlags();
    File.put(36, 0x72001000, 4);
    File.put(24, 0x10101, 4);
    ELFLoader Loader;
    auto Missing = Loader.loadBuffer(File.buffer());
    ASSERT_FALSE(bool(Missing));
    llvm::consumeError(Missing.takeError());
    File.put(0xec, 0x800, 4);
    auto Admitted = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Admitted)) << llvm::toString(Admitted.takeError());
    EXPECT_EQ(Admitted->Entry, 0x10100u);
    EXPECT_EQ(Admitted->instructionModeAt(Admitted->Entry),
              InstructionMode::MicroMIPS);
    File.put(36, 0x70001000, 4);
    auto Contradiction = Loader.loadBuffer(File.buffer());
    ASSERT_FALSE(bool(Contradiction));
    llvm::consumeError(Contradiction.takeError());
  }
}

TEST_P(MIPSLoader, FrameLengthsPointersAndCFIUseTargetByteOrder) {
  BinaryImage Image;
  Image.Arch = GetParam();
  Image.Bits = isMIPS64(GetParam()) ? Bitness::Bits64 : Bitness::Bits32;
  std::vector<uint8_t> Bytes;
  const auto Append = [&](uint64_t Value, unsigned Width) {
    for (unsigned I = 0; I < Width; ++I)
      Bytes.push_back(uint8_t(
          Value >> (8 * (archLittleEndian(GetParam()) ? I : Width - I - 1))));
  };
  Append(16, 4); // CIE length
  Append(0, 4);  // CIE id
  Bytes.insert(Bytes.end(), {1, 'z', 'R', 0, 1, 0x7c, 31, 1, 0, 0x0c, 29,
                             32}); // CFA = sp + 32
  const unsigned PointerBytes = Image.getPointerSize();
  const uint64_t FDEStart = Bytes.size();
  Append(10 + PointerBytes * 2, 4);
  Append(FDEStart + 4, 4); // backwards CIE offset
  Append(0x10100, PointerBytes);
  Append(0x180, PointerBytes);
  Append(0, 1); // empty augmentation
  Append(3, 1); // DW_CFA_advance_loc2
  Append(0x104, 2);
  Bytes.insert(Bytes.end(), {0x9f, 1}); // ra saved at CFA - 4
  Append(0, 4);
  const auto Frames =
      dwarf_eh::parseEHFrame(Image, {Bytes.data(), Bytes.size(), 0x30000}, {});
  EXPECT_EQ(Frames.ParseStatus, ExceptionParseStatus::Complete);
  ASSERT_EQ(Frames.CIEs.size(), 1u);
  EXPECT_EQ(Frames.CIEs[0].ReturnAddressRegister, 31u);
  ASSERT_EQ(Frames.FDEs.size(), 1u);
  EXPECT_EQ(Frames.FDEs[0].InitialLocation, 0x10100u);
  EXPECT_EQ(Frames.FDEs[0].AddressRange, 0x180u);
  ASSERT_EQ(Frames.FDEs[0].Instructions.size(), 2u);
  EXPECT_EQ(Frames.FDEs[0].Instructions.back().CodeOffset, 0x104u);
}

INSTANTIATE_TEST_SUITE_P(Profiles, MIPSLoader,
                         ::testing::Values(Arch::MIPS32, Arch::MIPS32EL,
                                           Arch::MIPS64, Arch::MIPS64EL));

} // namespace
