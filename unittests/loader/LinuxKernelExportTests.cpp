//===- LinuxKernelExportTests.cpp - Stripped Linux ELF exports -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise physical entries and kernel_symbol references at link addresses
/// without an ELF symbol table.
//===----------------------------------------------------------------------===//

#include "../../lib/loader/AArch64LinuxKallsyms.h"
#include "../web/NativeFixture.h"
#include "LinuxBootFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/ImageProfile.h"
#include "neverd/loader/LinuxKernelExports.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/BinaryFormat/ELF.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
namespace {

using web::test::nativePut;

constexpr uint64_t X64Base = 0xffffffff81000000;
constexpr uint64_t ARMBase = 0xffffffc080000000;
constexpr uint64_t X86Base = 0xc1000000;

std::string functionBTF(llvm::StringRef Name, unsigned Linkage,
                        unsigned Copies = 1, unsigned Proto = 1) {
  // A zero-argument FUNC_PROTO followed by one or two named FUNC records.
  const size_t Size = 12 * (1 + Copies);
  std::string Data(24 + Size, 0);
  nativePut(Data, 0, 0x0001eb9f, 4);
  nativePut(Data, 4, 24, 4);
  nativePut(Data, 12, Size, 4);
  nativePut(Data, 16, Size, 4);
  nativePut(Data, 20, Name.size() + 2, 4);
  nativePut(Data, 28, 13u << 24, 4);
  for (unsigned I = 0; I < Copies; ++I) {
    nativePut(Data, 36 + I * 12, 1, 4);
    nativePut(Data, 40 + I * 12, (12u << 24) | Linkage, 4);
    nativePut(Data, 44 + I * 12, Proto, 4);
  }
  Data.push_back(0);
  Data.append(Name.data(), Name.size());
  Data.push_back(0);
  return Data;
}

std::string strippedKernel(Arch Processor, bool Absolute = false,
                           bool Rodata = false, llvm::StringRef BTF = {}) {
  using namespace llvm::ELF;
  const bool Arm = Processor == Arch::AArch64, Wide = Processor != Arch::X86;
  const auto Base = Arm ? ARMBase : Wide ? X64Base : X86Base;
  const unsigned Width = Wide ? 8 : 4;
  const uint64_t FileSize = Rodata ? 0x1800 : 0x400;
  std::string B(Rodata ? 0x1800 : 0x800, 0);
  B.replace(0, 7, "\177ELF\2\1\1", 7);
  B[4] = Wide ? ELFCLASS64 : ELFCLASS32;
  nativePut(B, 16, ET_EXEC, 2);
  nativePut(B, 18, Arm ? EM_AARCH64 : Wide ? EM_X86_64 : EM_386, 2);
  nativePut(B, 20, 1, 4);
  nativePut(B, 24, Arm ? Base + 0x100 : 0x100100, Width);
  nativePut(B, 24 + Width, 64, Width);
  nativePut(B, 24 + Width * 2, 0x400, Width);
  unsigned Size = Wide ? 52 : 40;
  const int Sections = 8 + Rodata + !BTF.empty();
  for (const auto N : {Wide ? 64 : 52, Wide ? 56 : 32, 1, Wide ? 64 : 40,
                       Sections, Sections - 1}) {
    nativePut(B, Size, N, 2);
    Size += 2;
  }
  nativePut(B, 64, PT_LOAD, 4);
  nativePut(B, Wide ? 68 : 88, PF_R | PF_X, 4);
  unsigned At = Wide ? 80 : 72;
  for (uint64_t V : {Base, uint64_t(0x100000), FileSize, FileSize}) {
    nativePut(B, At, V, Width);
    At += Width;
  }
  nativePut(B, Wide ? 112 : 92, 4096, Width);
  for (unsigned O : {0x100, 0x110, 0x120})
    nativePut(B, O, Arm ? 0xd65f03c0u : 0xc3u, 4);
  std::string Names(1, 0);
  size_t Index = 0;
  const auto Section = [&](const std::string &Name, uint64_t Offset, unsigned N,
                           unsigned Flags = SHF_ALLOC,
                           unsigned T = SHT_PROGBITS) {
    const auto H = 0x400 + ++Index * (Wide ? 64 : 40);
    nativePut(B, H, Names.size(), 4);
    Names += Name;
    Names += '\0';
    nativePut(B, H + 4, T, 4);
    nativePut(B, H + 8, Flags, Width);
    nativePut(B, H + 8 + Width, Flags ? Base + Offset : 0, Width);
    nativePut(B, H + 8 + 2 * Width, Offset, Width);
    nativePut(B, H + 8 + 3 * Width, N, Width);
    nativePut(B, H + (Wide ? 48 : 32), 1, Width);
  };
  Section(".text", 0x100, 0x20, SHF_ALLOC | SHF_EXECINSTR);
  Section(".init.text", 0x120, 4, SHF_ALLOC | SHF_EXECINSTR);
  Section("__ex_table", 0x170, 12);
  Section("__ksymtab", 0x200, 24);
  Section("__ksymtab_gpl", 0x218, 12);
  Section("__ksymtab_strings", 0x240, 22);
  if (Rodata)
    Section(".rodata", 0x800, 0x1000);
  if (!BTF.empty()) {
    Section(".BTF", 0x280, BTF.size());
    B.replace(0x280, BTF.size(), BTF.str());
  }
  Section(".shstrtab", 0x300, Names.size() + 10, 0, SHT_STRTAB);
  B.replace(0x300, Names.size(), Names);
  B.replace(0x240, 22, "alpha\0beta\0counters\0\0\0", 22);
  At = 0x200;
  for (const unsigned V :
       {0x100, 0x240, 0x254, 0x110, 0x246, 0x254, 0x170, 0x24b, 0x254}) {
    nativePut(B, At, Absolute ? Base + V : V - At, 4);
    At += 4;
  }
  return B;
}

enum class Addresses { Absolute, Relative, PerCPU, PCRelative, Trailing };
struct KallsymsFixture {
  std::string Bytes;
  size_t Index, Sequence, Offsets, Count, Marker;
};

// One independent compressed group. Offsets refer to different labels at the
// same address, a branch-target marker, a prefix and a non-callable label.
KallsymsFixture x86Names(Arch ISA, Addresses Mode, bool Indexed,
                         llvm::StringRef BTF = {}) {
  const unsigned Width = ISA == Arch::X64 ? 8 : 4;
  const bool PC = Mode == Addresses::PCRelative;
  const bool After = PC || Mode == Addresses::Trailing;
  const unsigned Alignment = PC ? 4 : Width;
  const uint64_t Base = ISA == Arch::X64 ? X64Base : X86Base;
  KallsymsFixture F{};
  auto &B = F.Bytes;
  B = strippedKernel(ISA, false, true, BTF);
  nativePut(B, 0x104, ISA == Arch::X64 ? 0xfa1e0ff3 : 0xfb1e0ff3, 4);
  B[0x108] = B[0x109] = B[0x11c] = char(0xc3);
  constexpr const char *Names[] = {"T_text", "Talpha", "tinternal",
                                   "tlabel", "Tbeta",  "t__pfx_extra",
                                   "textra", "T_etext"};
  constexpr unsigned Offsets[] = {0, 0, 4, 9, 16, 20, 28, 32};
  // Android kernels can contain a u16 identity table preceded by zeroes.
  // It mimics a token index and 256 empty tokens. Earlier small integers
  // can then consume the whole count search budget before the real table.
  for (unsigned I = 0; I != 24; ++I)
    nativePut(B, 0x800 + I * 8, I + 1, 4);
  for (unsigned I = 0; I != 256; ++I)
    nativePut(B, 0xa00 + I * 2, I, 2);
  size_t P = 0xc80;
  auto Align = [&] { P = (P + Alignment - 1) & ~(size_t(Alignment) - 1); };
  auto Put = [&](uint64_t Value, unsigned Size) {
    nativePut(B, P, Value, Size);
    P += Size;
  };
  auto AddressesAt = [&] {
    F.Offsets = P;
    for (auto Delta : Offsets) {
      if (Mode == Addresses::Absolute)
        Put(Base + 0x100 + Delta, Width);
      else if (PC)
        Put(0x100 + Delta - P, 4);
      else
        Put(Mode == Addresses::PerCPU ? ~Delta : Delta, 4);
    }
    Align();
    if (!PC && Mode != Addresses::Absolute)
      Put(Base + 0x100, Width);
  };
  auto Permutation = [&] {
    F.Sequence = P;
    for (unsigned I : {7, 0, 5, 1, 4, 6, 2, 3}) {
      Put(0, 2);
      Put(I, 1);
    }
    Align();
  };
  if (!After)
    AddressesAt();
  F.Count = P;
  Put(8, 4);
  Align();
  for (unsigned I = 0; I != 8; ++I) {
    Put(1, 1);
    Put(I, 1);
  }
  F.Marker = P;
  Put(0, 4);
  Align();
  if (Indexed)
    Permutation();
  unsigned Token[256];
  const auto Start = P;
  for (unsigned I = 0; I != 256; ++I) {
    Token[I] = P - Start;
    llvm::StringRef S = I < 8 ? Names[I] : "x";
    B.replace(P, S.size(), S.str());
    P += S.size() + 1;
  }
  Align();
  F.Index = P;
  for (auto Offset : Token)
    Put(Offset, 2);
  if (After) {
    AddressesAt();
    Permutation();
  }
  return F;
}

TEST(LinuxKernelExports, KallsymsValidatesBothIndexOrdersAndAddressEncodings) {
  for (const auto ISA : {Arch::X86, Arch::X64})
    for (const auto Mode :
         {Addresses::Absolute, Addresses::Relative, Addresses::PerCPU,
          Addresses::PCRelative, Addresses::Trailing}) {
      SCOPED_TRACE(getArchName(ISA));
      SCOPED_TRACE(int(Mode));
      const auto Base = ISA == Arch::X64 ? X64Base : X86Base;
      const auto F = x86Names(
          ISA, Mode, Mode == Addresses::PerCPU || Mode == Addresses::Relative);
      auto I = loadBinaryBuffer({F.Bytes, "kernel"});
      ASSERT_TRUE(bool(I)) << llvm::toString(I.takeError());
      const auto *Internal = I->findSymbol("internal");
      ASSERT_NE(Internal, nullptr);
      EXPECT_EQ(Internal->Addr, Base + 0x104);
      EXPECT_TRUE(Internal->IsFunc);
      EXPECT_EQ(Internal->Size, 0u);
      ASSERT_NE(I->findSymbol("extra"), nullptr);
      EXPECT_TRUE(I->findSymbol("extra")->IsFunc);
      ASSERT_NE(I->findSymbol("label"), nullptr);
      EXPECT_FALSE(I->findSymbol("label")->IsFunc);
      EXPECT_EQ(I->findExport("internal"), nullptr);
      EXPECT_NE(I->findExport("alpha"), nullptr);
    }
}

TEST(LinuxKernelExports, X86DefinitionsCorroborateUniqueTextLabels) {
  for (const auto ISA : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(getArchName(ISA));
    const auto Base = ISA == Arch::X64 ? X64Base : X86Base;
    auto Check = [&](std::string Data, char Kind, bool Expected,
                     char Collision = 0) {
      SCOPED_TRACE(Kind);
      SCOPED_TRACE(Collision);
      auto F = x86Names(ISA, Addresses::Relative, true, Data);
      auto &B = F.Bytes;
      B.at(B.find("tlabel")) = Kind;
      if (Collision) {
        auto At = B.find("textra");
        B.replace(At, 6, "tlabel");
        B[At] = Collision;
      }
      auto Img = loadBinaryBuffer({B, "kernel"});
      ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
      unsigned Matches = 0;
      for (const auto &S : Img->Symbols) {
        if (S.Name != "label")
          continue;
        if (!Matches)
          EXPECT_EQ(S.Addr, Base + 0x109);
        EXPECT_EQ(S.IsFunc, Expected);
        EXPECT_EQ(S.Size, 0u);
        ++Matches;
      }
      EXPECT_EQ(Matches, Collision ? 2u : 1u);
      EXPECT_EQ(Img->findExport("label"), nullptr);
      EXPECT_NE(Img->findExport("alpha"), nullptr);
      ASSERT_NE(Img->findSymbol("internal"), nullptr);
      EXPECT_TRUE(Img->findSymbol("internal")->IsFunc);
    };
    for (unsigned Linkage : {0u, 1u}) {
      const auto Data = functionBTF("label", Linkage);
      Check(Data, 'T', true);
      Check(Data, 't', true);
      Check(Data, 'W', false);
      Check(Data, 'w', false);
      for (char Collision : {'T', 't', 'w', 'D'})
        Check(Data, 'T', false, Collision);
    }
    Check(functionBTF("other", 0), 'T', false);
    Check(functionBTF("label", 2), 'T', false);
    Check(functionBTF("label", 0, 2), 'T', false);
    Check(functionBTF("label", 1, 1, 2), 'T', false);
    Check("bad header", 'T', false);
  }
}

TEST(LinuxKernelExports, BrokenKallsymsLeavesIndependentExportsIntact) {
  for (unsigned Fault = 0; Fault != 6; ++Fault) {
    SCOPED_TRACE(Fault);
    auto F = x86Names(Arch::X64, Addresses::PCRelative, false);
    auto &B = F.Bytes;
    switch (Fault) {
    case 0:
      B[F.Index + 2] = 0;
      break;
    case 1:
      B[F.Sequence + 2] = 0;
      break;
    case 2:
      B[F.Count + 4] = 0;
      break;
    case 3:
      B[F.Marker] = 1;
      break;
    case 4:
      nativePut(B, F.Offsets + 7 * 4, 0x11f - F.Offsets - 7 * 4, 4);
      break;
    case 5:
      // Sorted and anchored, but a conflicting global Tbeta.
      nativePut(B, F.Offsets + 4 * 4, 0x111 - F.Offsets - 4 * 4, 4);
      break;
    }
    auto I = loadBinaryBuffer({B, "kernel"});
    ASSERT_TRUE(bool(I)) << llvm::toString(I.takeError());
    EXPECT_EQ(I->findSymbol("internal"), nullptr);
    EXPECT_NE(I->findExport("alpha"), nullptr);
  }
}

TEST(LinuxKernelExports, RelativeFieldsAbsoluteI386AndPhysicalEntry) {
  for (const auto A : {Arch::X64, Arch::AArch64, Arch::X86}) {
    for (bool Absolute : {false, true}) {
      if (Absolute && A != Arch::X86)
        continue;
      SCOPED_TRACE(getArchName(A));
      const auto Base = A == Arch::AArch64 ? ARMBase
                        : A == Arch::X64   ? X64Base
                                           : X86Base;
      const auto B = strippedKernel(A, Absolute);
      auto Image = loadBinaryBuffer({B, "kernel"});
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      EXPECT_EQ(Image->Entry, Base + 0x100);
      EXPECT_EQ(identifyImageProfile(*Image).Domain, ImageDomain::Kernel);
      ASSERT_NE(Image->findSymbol("alpha"), nullptr);
      ASSERT_NE(Image->findSymbol("beta"), nullptr);
      EXPECT_EQ(Image->findSymbol("alpha")->Addr, Base + 0x100);
      EXPECT_EQ(Image->findSymbol("beta")->Addr, Base + 0x110);
      EXPECT_NE(Image->findExport("alpha"), nullptr);
      EXPECT_EQ(Image->findSymbol("counters"), nullptr);
      EXPECT_EQ(Image->findExport("counters"), nullptr);
      // Object exports are useful to a module linker, but cannot seed
      // ordinary function discovery.
      auto Entries = linuxKernelExports(*Image);
      ASSERT_EQ(Entries.size(), 3u);
      EXPECT_EQ(Entries.back().Name, "counters");
      EXPECT_EQ(Entries.back().Address, Base + 0x170);
      EXPECT_FALSE(Entries.back().Version);
    }
  }
}

TEST(LinuxKernelExports, Arm64TextNamesOwnTokensAndRespectExpansionLimits) {
  auto Make = [] {
    linux_arm64::KernelSymbols Symbols;
    std::string Long(510, 'x');
    std::string TooLong = "T" + Long + "yz";
    Symbols.Tokens[1] = "T";
    Symbols.Tokens[2] = Long;
    Symbols.Tokens[3] = TooLong;
    Symbols.Tokens[4] = "Db";
    Symbols.Tokens[5] = "wside";
    Symbols.Tokens[255] = "y";
    Symbols.ExtendedNameLengths = true;
    linux_arm64::KernelTextNames Names(Symbols);
    Names.append(0x110, 0x118, {3, 1, 2, 255});
    Names.append(0x120, InvalidVA, {4, 1, 2, 255, 255, 1, 3});
    Names.append(0x130, InvalidVA, {1, 4, 1, 5, 3, 1, 0, 255});
    Names.append(0x140, InvalidVA, {1, 1, 0x80});
    // A two-byte encoded length is independent of expansion length.
    std::vector<uint8_t> Group(130, 255);
    Group[0] = 0x80;
    Group[1] = Group[2] = 1;
    Names.append(InvalidVA, InvalidVA, Group);
    return Names;
  };
  const auto Original = Make();
  const auto Names = Original;
  const std::string Full = std::string(510, 'x') + "y";
  EXPECT_TRUE(Names.supports(0, 0x100, 16, Full, false));
  EXPECT_FALSE(Names.supports(0, 0x100, 17, Full, false));
  // An independently recovered extent can cross the next label but
  // never a non-code boundary. The same dictionary backs all readers.
  EXPECT_TRUE(Names.supports(0, 0x100, 24, Full, true));
  EXPECT_FALSE(Names.supports(0, 0x100, 25, Full, true));
  EXPECT_EQ(Names.textLabel(0, 0x100, 16, false), Full);
  EXPECT_TRUE(Names.textLabel(0, 0x100, 17, false).empty());
  EXPECT_TRUE(Names.textLabel(2, 0x120, 1, true).empty());
  EXPECT_FALSE(Names.supports(1, 0x110, 1, Full, false));
  EXPECT_FALSE(Names.supports(1, 0x110, 1, Full + "y", false));
  EXPECT_FALSE(Names.supports(1, 0x110, 1, Full + "z", false));
  EXPECT_FALSE(Names.supports(2, 0x120, 1, "b", false));
  EXPECT_TRUE(Names.supports(2, 0x120, 1, "side", false));
  EXPECT_TRUE(Names.supports(2, 0x120, 1, "y", false));
  EXPECT_FALSE(Names.supports(3, 0x130, 1, "", false));
  const std::string Extended(127, 'y');
  EXPECT_TRUE(Names.supports(4, 0x140, 0, Extended, false));
  EXPECT_FALSE(Names.supports(4, 0x140, 1, Extended, false));
}

TEST(LinuxKernelExports, Arm64GlobalDefinitionNeedsBothTablesAndCode) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::Raw;
  auto &S = Image.addSegment("Image", ARMBase, 0x200);
  S.Data.resize(0x200);
  S.FileSz = S.Data.size();
  S.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  const va_t Entry = ARMBase + 0x100;
  auto Meta = std::make_shared<AArch64LinuxKernelMetadata>();
  Image.AArch64LinuxKernel = Meta;
  linux_arm64::KernelSymbols Symbols;
  Symbols.Tokens[1] = "Tguest";
  Symbols.Tokens[2] = "tguest";
  Symbols.Tokens[3] = "Wguest";
  Symbols.Tokens[4] = "Tguests";
  Symbols.Tokens[5] = "Dguest";
  auto Labels = [&](uint8_t First, uint8_t Second, unsigned Length = 4) {
    auto Names = std::make_shared<linux_arm64::KernelTextNames>(Symbols);
    Names->append(Entry + Length, InvalidVA, {1, First});
    Names->append(Entry + 12, InvalidVA, {1, Second});
    Meta->EmbeddedTextStarts = {Entry, Entry + 8};
    Meta->EmbeddedTextNames = Names;
  };
  auto BTF = [&](unsigned Linkage, unsigned Copies = 1, unsigned Proto = 1) {
    auto Data = functionBTF("guest", Linkage, Copies, Proto);
    Image.Raw.assign(0x201, 0);
    Image.Raw.insert(Image.Raw.end(), Data.begin(), Data.end());
  };
  Labels(1, 4);
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  for (unsigned Linkage : {0u, 1u}) {
    BTF(Linkage);
    auto Definitions = linuxArm64TextDefinitions(Image);
    ASSERT_EQ(Definitions.size(), 1u);
    EXPECT_EQ(Definitions.front().Name, "guest");
    EXPECT_EQ(Definitions.front().Address, Entry);
    EXPECT_EQ(linuxArm64TextDefinitions(Image, Entry).size(), 1u);
    EXPECT_TRUE(linuxArm64TextDefinitions(Image, Entry + 4).empty());
    EXPECT_TRUE(linuxArm64TextDefinitions(Image, Entry + 8).empty());
    std::string Display = "sub_100";
    nameSelectedKernelFunction(Image, Entry, Display);
    EXPECT_EQ(Display, "guest");
    Display = "known";
    nameSelectedKernelFunction(Image, Entry, Display);
    EXPECT_EQ(Display, "known");
    EXPECT_TRUE(linuxArm64TextExports(Image).empty());
    EXPECT_TRUE(linuxKernelExports(Image).empty());
    EXPECT_TRUE(Image.Symbols.empty());
  }
  const auto OtherTable = Image.Raw;
  Image.Raw.insert(Image.Raw.end(), OtherTable.begin(), OtherTable.end());
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  BTF(2);
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  BTF(1, 2);
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  BTF(1, 1, 2);
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  BTF(1);
  for (unsigned I : {1, 2, 3}) {
    Labels(1, I);
    EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  }
  for (unsigned I : {2, 3, 4, 5}) {
    Labels(I, 4);
    EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  }
  Labels(1, 4, 3);
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  Labels(1, 4);
  Meta->ReadOnlyData = {Entry, Entry + 4};
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  Meta->ReadOnlyData = {};
  Meta->ReplacementRanges.emplace_back(Entry, Entry + 4);
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  Meta->ReplacementRanges.clear();
  S.Flags = SegmentFlags::Readable;
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  S.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Image.Exports.push_back({"native", 1, Entry});
  EXPECT_TRUE(linuxArm64TextDefinitions(Image).empty());
  Image.Exports.clear();

  // Restricted Fast reads of EFI-stub Images have mapped bytes but no
  // duplicate of the whole input. Do not index virtual tails or pick
  // arbitrarily between multiple file-backed tables.
  Image.Format = BinaryFormat::COFF;
  Image.LoadOnlyFunctionEntries.insert(Entry);
  const auto Table = std::exchange(Image.Raw, {});
  auto Map = [&](va_t Address) -> Segment & {
    auto &Data = Image.addSegment("types", Address, Table.size());
    Data.Flags = SegmentFlags::Readable;
    Data.FileOff = Address - ARMBase;
    Data.FileSz = Table.size();
    Data.Data = Table;
    return Data;
  };
  auto &First = Map(ARMBase + 0x1000);
  --First.FileSz;
  EXPECT_TRUE(linuxArm64TextDefinitions(Image, Entry).empty());
  ++First.FileSz;
  std::string Display = "sub_100";
  nameSelectedKernelFunction(Image, Entry, Display);
  EXPECT_EQ(Display, "guest");
  Map(ARMBase + 0x2000);
  EXPECT_TRUE(linuxArm64TextDefinitions(Image, Entry).empty());
}

TEST(LinuxKernelExports, Arm64LegacyBootLiteralsRequireTheLoopAndLinkedBase) {
  std::string B(0x400, 0);
  nativePut(B, 0, 0x14000010, 4);
  nativePut(B, 8, 0x80000, 8);
  nativePut(B, 16, 0x2000, 8);
  nativePut(B, 56, 0x644d5241, 4);
  constexpr uint32_t Words[] = {
      0x18000309, 0x1800030a, 0x92c007eb, 0xf2b0000b, 0xf280000b, 0x8b17016b,
      0x8b0b0129, 0x8b0a012a, 0xeb0a013f, 0x54000102, 0xa8c1b12b, 0xf85f812d,
      0x71100d9f, 0x54ffff61, 0x8b1701ad, 0xf837696d, 0x17fffff8};
  for (size_t I = 0; I < std::size(Words); ++I)
    nativePut(B, 0x80 + 4 * I, Words[I], 4);
  constexpr auto Linked = ARMBase + 0x80000;
  nativePut(B, 0xe0, 0x80300, 4);
  nativePut(B, 0xe4, 48, 4);
  nativePut(B, 0x300, Linked + 0x200, 8);
  nativePut(B, 0x308, llvm::ELF::R_AARCH64_RELATIVE, 8);
  nativePut(B, 0x310, Linked, 8);
  linux_arm64::KernelSymbols Symbols;
  Symbols.ImageBase = 0x100000;
  Symbols.LinkText = Linked;
  const auto Read = [&](const std::string &Data,
                        unsigned Length = sizeof(Words)) {
    Symbols.RelaStart.reset();
    Symbols.RelaEnd.reset();
    const bool Found = linux_arm64::readLegacyBootRelocations(
        Symbols, llvm::arrayRefFromStringRef(Data), 0x80, Length);
    EXPECT_EQ(Symbols.RelaStart.has_value(), Found);
    EXPECT_EQ(Symbols.RelaEnd.has_value(), Found);
    if (Found) {
      EXPECT_EQ(Symbols.RelaStart, 0x100300u);
      EXPECT_EQ(Symbols.RelaEnd, 0x100330u);
    }
    return Found;
  };
  EXPECT_TRUE(Read(B));
  EXPECT_FALSE(Read(B, sizeof(Words) - 4));
  EXPECT_FALSE(Read(B.substr(0, 0x32f)));
  const auto Reject = [&](unsigned At, uint64_t Value, unsigned Width = 4) {
    SCOPED_TRACE(At);
    auto Bad = B;
    nativePut(Bad, At, Value, Width);
    EXPECT_FALSE(Read(Bad));
  };
  Reject(0x80, 0x58000309); // 64-bit load
  Reject(0x84, 0x1800032a); // unrelated size literal
  Reject(0x88, 0x92c007cb); // different KIMAGE_VADDR
  Reject(0xac, 0xd503201f); // missing load of the addend
  Reject(0xe0, 0x7fff8);
  Reject(0xe0, 0x80301);
  Reject(0xe4, 47);
  Symbols.LinkText = 0;
  EXPECT_FALSE(Read(B));
  Symbols.RelativeBaseField = 0x200;
  EXPECT_TRUE(Read(B));
  Reject(0x300, Linked + 0x208, 8);
  Reject(0x310, Linked + 8, 8);
  Reject(0x318, Linked + 0x200, 8);
  Symbols.ImageBase = InvalidVA - 0x310;
  EXPECT_FALSE(Read(B));
}

TEST(LinuxKernelExports, Arm64RelocatedPairsNeedEveryValueNameAndCRC) {
  constexpr va_t Base = 0x400000;
  std::string B(0x400, 0);
  nativePut(B, 0, 0x14000010, 4);
  nativePut(B, 16, 0x2000, 8);
  nativePut(B, 56, 0x644d5241, 4);
  B.replace(0x230, 11, "alpha\0zeta\0", 11);
  const auto Record = [&](unsigned I, unsigned VA, uint64_t Value) {
    nativePut(B, 0x300 + I * 24, ARMBase + VA, 8);
    nativePut(B, 0x308 + I * 24, llvm::ELF::R_AARCH64_RELATIVE, 8);
    nativePut(B, 0x310 + I * 24, Value, 8);
  };
  // Not in address order. A prefilled slot agreeing with the RELA is valid.
  Record(0, 0x228, 0);
  Record(1, 0x200, ARMBase + 0x100);
  Record(2, 0x218, ARMBase + 0x236);
  Record(3, 0x120, ARMBase + 0x130);
  Record(4, 0x208, ARMBase + 0x230);
  Record(5, 0x210, ARMBase + 0x1ff8);
  Record(6, 0x220, 0xff123456);
  nativePut(B, 0x218, ARMBase + 0x236, 8);
  BinaryImage Image;
  Image.Base = Base;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::Raw;
  Image.Raw.assign(B.begin(), B.end());
  auto &S = Image.addSegment("Image", Base, 0x2000);
  S.Data.assign(B.begin(), B.end());
  S.FileSz = S.Data.size();
  auto Meta = std::make_shared<AArch64LinuxKernelMetadata>();
  Meta->ReadOnlyData = {Base + 0x200, Base + 0x300};
  Meta->LinkedTextBase = ARMBase;
  Meta->BootRelocations = {Base + 0x300, 7 * 24};
  Meta->ExportBoundaries = {{"__start___ksymtab", Base + 0x200},
                            {"__stop___ksymtab", Base + 0x210},
                            {"__start___ksymtab_gpl", Base + 0x210},
                            {"__stop___ksymtab_gpl", Base + 0x220},
                            {"__start___kcrctab", Base + 0x220},
                            {"__stop___kcrctab", Base + 0x228},
                            {"__start___kcrctab_gpl", Base + 0x228},
                            {"__stop___kcrctab_gpl", Base + 0x230}};
  Image.AArch64LinuxKernel = Meta;
  const auto Entries = linuxKernelExports(Image);
  ASSERT_EQ(Entries.size(), 2u);
  EXPECT_EQ(Entries[0].Name, "alpha");
  EXPECT_EQ(Entries[0].Address, Base + 0x100);
  EXPECT_EQ(Entries[0].Version, 0xff123456u);
  EXPECT_EQ(Entries[1].Name, "zeta");
  EXPECT_EQ(Entries[1].Address, Base + 0x1ff8);
  EXPECT_EQ(Entries[1].Version, 0u);
  EXPECT_TRUE(std::equal(S.Data.begin(), S.Data.end(), Image.Raw.begin()));
  const auto Reject = [&](unsigned At, uint64_t Value) {
    SCOPED_TRACE(At);
    auto Bad = B;
    nativePut(Bad, At, Value, 8);
    S.Data.assign(Bad.begin(), Bad.end());
    EXPECT_TRUE(linuxKernelExports(Image).empty());
    S.Data.assign(B.begin(), B.end());
  };
  Reject(0x218, ARMBase + 0x230);
  Reject(0x300, ARMBase + 0x108); // absent CRC, even when zero
  Reject(0x308, llvm::ELF::R_AARCH64_ABS64);
  Reject(0x310, uint64_t(1) << 32);
  Reject(0x328, ARMBase + 0x2000);
  Reject(0x330, ARMBase + 0x238); // no RELA for a prefilled name
  Reject(0x348, ARMBase + 0x228); // duplicate
  Reject(0x348, ARMBase + 0x1ff); // partial overlap
  Reject(0x348, ARMBase + 0x20c);
  Reject(0x368, (uint64_t(1) << 32) | llvm::ELF::R_AARCH64_RELATIVE);
  Meta->BootRelocations.second -= 1;
  EXPECT_TRUE(linuxKernelExports(Image).empty());
  Meta->BootRelocations = {Base + 0x300, 0};
  EXPECT_TRUE(linuxKernelExports(Image).empty());
}

TEST(LinuxKernelExports, Arm64InlineVersionsNeedDirectCRCConfiguration) {
  std::string B(0x500, 0);
  nativePut(B, 0, 0x14000010, 4);
  nativePut(B, 16, 0x2000, 8);
  nativePut(B, 56, 0x644d5241, 4);
  nativePut(B, 0x220, 0xb678366f, 4);
  nativePut(B, 0x224, 0x88, 4);
  B.replace(0x228, 11, "alpha\0zeta\0", 11);
  constexpr uint64_t Pointers[] = {0x100, 0x228, 0x180, 0x22e};
  for (size_t I = 0; I < std::size(Pointers); ++I) {
    nativePut(B, 0x300 + I * 24, ARMBase + 0x200 + 8 * I, 8);
    nativePut(B, 0x308 + I * 24, llvm::ELF::R_AARCH64_RELATIVE, 8);
    nativePut(B, 0x310 + I * 24, ARMBase + Pointers[I], 8);
  }
  BinaryImage Image;
  Image.Base = 0;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::Raw;
  auto &S = Image.addSegment("Image", 0, 0x2000);
  auto Meta = std::make_shared<AArch64LinuxKernelMetadata>();
  Meta->ReadOnlyData = {0x200, 0x300};
  Meta->LinkedTextBase = ARMBase;
  Meta->BootRelocations = {0x300, 4 * 24};
  Meta->ExportBoundaries = {
      {"__start___ksymtab", 0x200},     {"__stop___ksymtab", 0x210},
      {"__start___ksymtab_gpl", 0x210}, {"__stop___ksymtab_gpl", 0x220},
      {"__start___kcrctab", 0x220},     {"__stop___kcrctab", 0x224},
      {"__start___kcrctab_gpl", 0x224}, {"__stop___kcrctab_gpl", 0x228}};
  Image.AArch64LinuxKernel = Meta;
  const auto Read = [&](const std::string &Tail) {
    auto File = B + Tail;
    Image.Raw.assign(File.begin(), File.end());
    S.Data.assign(File.begin(), File.end());
    S.FileSz = S.Data.size();
    return linuxKernelExports(Image);
  };
  const std::string Config =
      "CONFIG_ARM64=y\nCONFIG_IKCONFIG=y\nCONFIG_MODULES=y\n";
  const std::string Versioned = Config + "CONFIG_MODVERSIONS=y\n";
  const auto Direct = linux_test::embeddedConfig(Versioned);
  for (const auto &Tail :
       {Direct, linux_test::embeddedConfig(
                    Versioned + "# CONFIG_MODULE_REL_CRCS is not set\n")}) {
    const auto Entries = Read(Tail);
    ASSERT_EQ(Entries.size(), 2u);
    EXPECT_EQ(Entries[0].Name, "alpha");
    EXPECT_EQ(Entries[0].Version, 0xb678366fu);
    EXPECT_EQ(Entries[1].Name, "zeta");
    EXPECT_EQ(Entries[1].Version, 0x88u);
  }
  EXPECT_TRUE(Read("").empty());
  EXPECT_TRUE(Read(Direct + Direct).empty());
  EXPECT_TRUE(Read(linux_test::embeddedConfig(Config)).empty());
  EXPECT_TRUE(
      Read(linux_test::embeddedConfig(Versioned + "CONFIG_MODULE_REL_CRCS=y\n"))
          .empty());
  Meta->ExportBoundaries["__stop___kcrctab"] += 4;
  EXPECT_TRUE(Read(Direct).empty());
  Meta->ExportBoundaries["__stop___kcrctab"] -= 4;
  nativePut(B, 0x360, ARMBase + 0x220, 8);
  nativePut(B, 0x368, llvm::ELF::R_AARCH64_RELATIVE, 8);
  Meta->BootRelocations.second += 24;
  EXPECT_TRUE(Read(Direct).empty());
  nativePut(B, 0x360, ARMBase + 0x224, 8);
  nativePut(B, 0x368, llvm::ELF::R_AARCH64_ABS32, 8);
  EXPECT_TRUE(Read(Direct).empty()); // nonzero stored value
  nativePut(B, 0x224, 0, 4);
  const auto Weak = Read(Direct);
  ASSERT_EQ(Weak.size(), 2u);
  EXPECT_EQ(Weak[1].Version, 0u);
  nativePut(B, 0x370, 1, 8);
  EXPECT_TRUE(Read(Direct).empty());
  nativePut(B, 0x370, 0, 8);
  nativePut(B, 0x368, (uint64_t(1) << 32) | llvm::ELF::R_AARCH64_ABS32, 8);
  EXPECT_TRUE(Read(Direct).empty());
  nativePut(B, 0x368, llvm::ELF::R_AARCH64_ABS32, 8);
  nativePut(B, 0x360, ARMBase + 0x225, 8);
  EXPECT_TRUE(Read(Direct).empty());
  nativePut(B, 0x360, ARMBase + 0x224, 8);
  std::copy_n(B.data() + 0x360, 24, B.data() + 0x378);
  Meta->BootRelocations.second += 24;
  EXPECT_TRUE(Read(Direct).empty());
}

TEST(LinuxKernelExports, Arm64AbsolutePairsUseTheLinkedTextAndBootSize) {
  // Old Android kernels store unsigned long CRC slots and omit namespaces.
  // Include a zero-filled object outside the file and a suffix in the pool.
  for (const auto Base : {uint64_t(0), uint64_t(0x400000), ARMBase}) {
    SCOPED_TRACE(Base);
    std::string B(0x400, 0);
    nativePut(B, 0, 0x14000010, 4);
    nativePut(B, 16, 0x2000, 8);
    nativePut(B, 56, 0x644d5241, 4);
    auto Pair = [&](unsigned At, unsigned Value, unsigned Name) {
      nativePut(B, At, ARMBase + Value, 8);
      nativePut(B, At + 8, ARMBase + Name, 8);
    };
    Pair(0x200, 0x100, 0x248);
    Pair(0x210, 0x1ff8, 0x24e);
    Pair(0x220, 0x180, 0x24f);
    nativePut(B, 0x230, 0x87654321, 8);
    nativePut(B, 0x238, 11, 8);
    nativePut(B, 0x240, 13, 8);
    B.replace(0x248, 11, "alpha\0zeta\0", 11);

    BinaryImage Image;
    Image.Base = Base;
    Image.Arch = Arch::AArch64;
    Image.Format = BinaryFormat::Raw;
    Image.Raw.assign(B.begin(), B.end());
    auto &S = Image.addSegment("Image", Base, 0x2000);
    S.Data.assign(B.begin(), B.end());
    S.FileSz = S.Data.size();
    auto Meta = std::make_shared<AArch64LinuxKernelMetadata>();
    Meta->ReadOnlyData = {Base + 0x200, Base + 0x300};
    Meta->LinkedTextBase = ARMBase;
    Meta->ExportBoundaries = {{"__start___ksymtab", Base + 0x200},
                              {"__stop___ksymtab", Base + 0x220},
                              {"__start___ksymtab_gpl", Base + 0x220},
                              {"__stop___ksymtab_gpl", Base + 0x230},
                              {"__start___kcrctab", Base + 0x230},
                              {"__stop___kcrctab", Base + 0x240},
                              {"__start___kcrctab_gpl", Base + 0x240},
                              {"__stop___kcrctab_gpl", Base + 0x248}};
    Image.AArch64LinuxKernel = Meta;
    auto Entries = linuxKernelExports(Image);
    ASSERT_EQ(Entries.size(), 3u);
    EXPECT_EQ(Entries[0].Name, "alpha");
    EXPECT_EQ(Entries[0].Version, 0x87654321u);
    EXPECT_EQ(Entries[0].Address, Base + 0x100);
    EXPECT_EQ(Entries[1].Name, "zeta");
    EXPECT_EQ(Entries[1].Version, 11u);
    EXPECT_EQ(Entries[1].Address, Base + 0x1ff8);
    EXPECT_EQ(Entries[2].Name, "eta");
    EXPECT_EQ(Entries[2].Version, 13u);
    EXPECT_TRUE(Entries[2].Namespace.empty());
    EXPECT_EQ(Entries[2].Address, Base + 0x180);
    auto Reject = [&](unsigned At, uint64_t Value) {
      SCOPED_TRACE(At);
      auto Corrupt = B;
      nativePut(Corrupt, At, Value, 8);
      S.Data.assign(Corrupt.begin(), Corrupt.end());
      EXPECT_TRUE(linuxKernelExports(Image).empty());
      S.Data.assign(B.begin(), B.end());
    };
    Reject(0x200, ARMBase - 1);
    Reject(0x220, ARMBase + 0x2000);
    Reject(0x208, ARMBase + 0x230);
    Reject(0x218, ARMBase + 0x248);
    Reject(0x228, ARMBase + 0x248);
    Reject(0x240, uint64_t(1) << 32);
    Meta->LinkedTextBase.reset();
    EXPECT_TRUE(linuxKernelExports(Image).empty());
    Meta->LinkedTextBase = ARMBase;
    Image.Raw[56] = 0;
    EXPECT_TRUE(linuxKernelExports(Image).empty());
    Image.Raw[56] = 'A';
    Meta->ExportBoundaries["__stop___kcrctab_gpl"] -= 4;
    EXPECT_TRUE(linuxKernelExports(Image).empty());
    for (auto &Entry : Meta->ExportBoundaries)
      if (Entry.first.find("kcrctab") != std::string::npos)
        Entry.second = Base + 0x230;
    Entries = linuxKernelExports(Image);
    ASSERT_EQ(Entries.size(), 3u);
    EXPECT_FALSE(Entries[0].Version);
  }
}

TEST(LinuxKernelExports, FlatArm64UsesExactBoundariesAndParallelVersions) {
  auto B = strippedKernel(Arch::AArch64);
  nativePut(B, 0x224, 7, 4);
  nativePut(B, 0x228, 11, 4);
  nativePut(B, 0x22c, 13, 4);
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::Raw;
  auto &S = Image.addSegment("Image", ARMBase, B.size());
  S.Data.assign(B.begin(), B.end());
  S.FileSz = S.Data.size();
  auto Meta = std::make_shared<AArch64LinuxKernelMetadata>();
  Meta->ReadOnlyData = {ARMBase + 0x180, ARMBase + 0x300};
  Meta->ExportBoundaries = {{"__start___ksymtab", ARMBase + 0x200},
                            {"__stop___ksymtab", ARMBase + 0x218},
                            {"__start___ksymtab_gpl", ARMBase + 0x218},
                            {"__stop___ksymtab_gpl", ARMBase + 0x224},
                            {"__start___kcrctab", ARMBase + 0x224},
                            {"__stop___kcrctab", ARMBase + 0x22c},
                            {"__start___kcrctab_gpl", ARMBase + 0x22c},
                            {"__stop___kcrctab_gpl", ARMBase + 0x230}};
  Image.AArch64LinuxKernel = Meta;
  auto Exports = linuxKernelExports(Image);
  ASSERT_EQ(Exports.size(), 3u);
  EXPECT_EQ(Exports[0].Version, 7u);
  EXPECT_EQ(Exports[1].Version, 11u);
  EXPECT_EQ(Exports[2].Version, 13u);
  EXPECT_EQ(Exports[2].Name, "counters");
  EXPECT_EQ(Exports[2].Address, ARMBase + 0x170);
  EXPECT_TRUE(Exports[0].Namespace.empty());
  // The namespace uses its own PREL32 field. A literal zero has no
  // namespace even when other entries point to a shared string.
  S.Data[0x254] = 'N';
  std::fill_n(S.Data.begin() + 0x214, 4, 0);
  const auto Named = linuxKernelExports(Image);
  ASSERT_EQ(Named.size(), 3u);
  EXPECT_EQ(Named[0].Namespace, "N");
  EXPECT_TRUE(Named[1].Namespace.empty());
  EXPECT_EQ(Named[2].Namespace, "N");
  // Export bindings may include data. Explicit code queries additionally
  // need an exact text name, four bytes and a legal entry address.
  S.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  EXPECT_TRUE(linuxArm64TextExports(Image).empty());
  linux_arm64::KernelSymbols Symbols;
  Symbols.Tokens[1] = "Talpha";
  Symbols.Tokens[2] = "Tother";
  Symbols.Tokens[3] = "Dcounters";
  auto Names = std::make_shared<linux_arm64::KernelTextNames>(Symbols);
  Meta->EmbeddedTextStarts = {ARMBase + 0x100, ARMBase + 0x110,
                              ARMBase + 0x170};
  Names->append(ARMBase + 0x110, InvalidVA, {1, 1});
  Names->append(ARMBase + 0x170, InvalidVA, {1, 2});
  Names->append(ARMBase + 0x180, InvalidVA, {1, 3});
  Meta->EmbeddedTextNames = Names;
  auto Text = linuxArm64TextExports(Image);
  ASSERT_EQ(Text.size(), 1u);
  EXPECT_EQ(Text[0].Name, "alpha");
  EXPECT_EQ(Text[0].Version, 7u);
  EXPECT_EQ(Text[0].Namespace, "N");
  EXPECT_EQ(linuxArm64TextExports(Image, ARMBase + 0x100).size(), 1u);
  EXPECT_TRUE(linuxArm64TextExports(Image, ARMBase + 0x104).empty());
  EXPECT_TRUE(linuxArm64TextExports(Image, ARMBase + 0x110).empty());
  EXPECT_TRUE(Image.Exports.empty());
  EXPECT_TRUE(Image.Symbols.empty());
  Image.Exports.push_back({"native", 1, ARMBase + 0x100});
  EXPECT_TRUE(linuxArm64TextExports(Image).empty());
  Image.Exports.clear();
  Meta->ReplacementRanges.emplace_back(ARMBase + 0x100, ARMBase + 0x108);
  EXPECT_TRUE(linuxArm64TextExports(Image).empty());
  Meta->ReplacementRanges.clear();
  S.Flags = SegmentFlags::Readable;
  EXPECT_TRUE(linuxArm64TextExports(Image).empty());
  S.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  std::fill_n(S.Data.begin() + 0x214, 4, 0x7f);
  EXPECT_TRUE(linuxKernelExports(Image).empty());
  EXPECT_TRUE(linuxArm64TextExports(Image).empty());
  std::fill_n(S.Data.begin() + 0x214, 4, 0);
  ASSERT_EQ(linuxKernelExports(Image).size(), 3u);
  Meta->ExportBoundaries["__stop___kcrctab"] -= 4;
  EXPECT_TRUE(linuxKernelExports(Image).empty());
  EXPECT_TRUE(linuxArm64TextExports(Image).empty());
  Meta->ExportBoundaries["__stop___kcrctab"] += 4;
  Meta->ExportBoundaries.erase("__start___ksymtab_gpl");
  EXPECT_TRUE(linuxKernelExports(Image).empty());
}

TEST(LinuxKernelExports, AssemblyExportCanHaveNoNamespaceField) {
  auto B = strippedKernel(Arch::X64);
  nativePut(B, 0x208, 0, 4);
  auto Image = loadBinaryBuffer({B, "kernel"});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_NE(Image->findExport("alpha"), nullptr);
  EXPECT_NE(Image->findExport("beta"), nullptr);
}

TEST(LinuxKernelExports, TextOnlyArm64NeedsTwoProvenRunsAndOneWholePool) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::COFF;
  auto &S = Image.addSegment(".text", ARMBase, 0x1000);
  S.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  S.FileSz = S.Size;
  auto K = std::make_shared<AArch64LinuxKernelMetadata>();
  Image.AArch64LinuxKernel = K;
  K->ReadOnlyData = {ARMBase + 0x180, ARMBase + 0xf00};
  linux_arm64::KernelSymbols Symbols;
  const llvm::StringRef Tokens[] = {"Tbeta", "Tzeta", "Talpha", "Tkappa"};
  for (unsigned I = 0; I < 4; ++I)
    Symbols.Tokens[I] = Tokens[I];
  auto Names = std::make_shared<linux_arm64::KernelTextNames>(Symbols);
  for (uint8_t I = 0; I < 4; ++I) {
    K->EmbeddedTextStarts.push_back(ARMBase + 0x100 + I * 16);
    Names->append(ARMBase + 0x110 + I * 16, InvalidVA, {1, I});
  }
  K->EmbeddedTextNames = Names;
  std::string B(S.FileSz, 0);
  auto Emit = [&](unsigned Start) {
    unsigned Pool = Start + 4 * 16;
    for (unsigned I = 0; I < 4; ++I) {
      auto Name = Tokens[I].drop_front();
      const unsigned Record = Start + I * 12;
      nativePut(B, Record, 0x100 + I * 16 - Record, 4);
      nativePut(B, Record + 4, Pool - (Record + 4), 4);
      nativePut(B, Start + 4 * 12 + 4 * I, 11 + I, 4);
      B.replace(Pool, Name.size(), Name.str());
      Pool += Name.size() + 1;
    }
  };
  // Ordinary data can have the right spelling offsets and CRC boundary
  // many times over. Self-references must not exhaust the search budget.
  for (unsigned At = 0x500; At < 0xf00; At += 0x80) {
    Emit(At);
    nativePut(B, At, 8, 4);
  }
  auto Read = [&] {
    K->ExportBoundaries.clear();
    S.Data.assign(B.begin(), B.end());
    linux_arm64::recoverTextOnlyExportTables(Image, *K);
    return linuxKernelExports(Image);
  };
  Emit(0x200);
  const auto Rows = Read();
  ASSERT_EQ(Rows.size(), 4u);
  EXPECT_EQ(Rows[2].Name, "alpha");
  EXPECT_EQ(Rows[2].Version, 13u);
  EXPECT_EQ(Rows[2].Address, ARMBase + 0x120);
  EXPECT_EQ(linuxArm64TextExports(Image).size(), 4u);
  K->ExportBoundaries.erase("__stop___ksymtab_gpl");
  linux_arm64::recoverTextOnlyExportTables(Image, *K);
  EXPECT_TRUE(linuxKernelExports(Image).empty());
  // The correct label at a different address cannot confirm the record.
  nativePut(B, 0x200, 0x110 - 0x200, 4);
  EXPECT_TRUE(Read().empty());
  Emit(0x200);
  // A shifted string leaves one unaccounted byte after the CRC array.
  B[0x240] = 0;
  nativePut(B, 0x204, 0x241 - 0x204, 4);
  EXPECT_TRUE(Read().empty());
  Emit(0x200);
  // Leave a hole within the pool while the names remain unchanged.
  B.insert(0x24a, 1, 0);
  B.pop_back();
  nativePut(B, 0x21c, 0x24b - 0x21c, 4);
  nativePut(B, 0x228, 0x251 - 0x228, 4);
  EXPECT_TRUE(Read().empty());
  B.erase(0x24a, 1);
  B.push_back(0);
  Emit(0x200);
  ASSERT_EQ(Read().size(), 4u);
  Emit(0x400);
  EXPECT_TRUE(Read().empty());
}

TEST(LinuxKernelExports, BrokenStringsAndDuplicateNamesInvalidateTheTable) {
  for (unsigned Field : {0x204, 0x208, 0x210, 0x220}) {
    SCOPED_TRACE(Field);
    auto B = strippedKernel(Arch::X64);
    nativePut(B, Field, (Field == 0x210 ? 0x240 : 0x388) - Field, 4);
    auto Image = loadBinaryBuffer({B, "kernel"});
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->findSymbol("alpha"), nullptr);
    EXPECT_EQ(Image->findExport("beta"), nullptr);
  }
}

TEST(LinuxKernelExports, UserspaceAndUnalignedArmTextDoNotGainNames) {
  for (bool Arm : {true, false}) {
    auto B = strippedKernel(Arm ? Arch::AArch64 : Arch::X64);
    if (Arm)
      nativePut(B, 0x200, 0x101u - 0x200u, 4);
    else
      B[B.find("__ex_table")] = 'x';
    auto Image = loadBinaryBuffer({B, "other"});
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_EQ(Image->findSymbol("alpha"), nullptr);
    if (!Arm) {
      EXPECT_EQ(Image->Entry, 0x100100u);
      EXPECT_NE(identifyImageProfile(*Image).Domain, ImageDomain::Kernel);
    }
  }
}

} // namespace
} // namespace neverd
