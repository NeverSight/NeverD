//===- LinuxBootTests.cpp - Linux kernel boot containers -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Inert Android, arm64 and x86 images. No external symbol file or kernel
/// build is needed to exercise either native input path.
//===----------------------------------------------------------------------===//

#include "../web/NativeFixture.h"
#include "LinuxBootFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/ImageProfile.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/LinuxKernelBuild.h"
#include "neverd/loader/LinuxKernelConfig.h"
#include "neverd/loader/LinuxModuleImports.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/CRC.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/SHA256.h"

#include <fstream>

namespace neverd {
namespace {

using linux_test::bzImage;
using web::test::nativePut;

std::string armImage() {
  std::string B(128, 0);
  nativePut(B, 0, 0x14000010, 4);
  nativePut(B, 16, 0x1000, 4);
  nativePut(B, 56, 0x644d5241, 4);
  nativePut(B, 64, 0xd65f03c0, 4);
  return B;
}

std::string gzipImage() {
  // Python gzip.compress(armImage(), mtime=0).
  return llvm::fromHex(
      "1f8b08000000000002ff13606010614006020c4401c720df14107d80"
      "39fe1a030500001149838b80000000");
}

std::string lz4(llvm::StringRef Body) {
  // One literal-only legacy block.
  std::string Out = llvm::fromHex("02214c1800000000f0");
  size_t Extra = Body.size() - 15;
  Out.append(Extra / 255, char(255));
  Out += char(Extra % 255);
  Out += Body.str();
  nativePut(Out, 4, Out.size() - 8, 4);
  return Out;
}

std::string android(unsigned Version, llvm::StringRef Kernel) {
  const unsigned Page = Version >= 3 ? 4096 : 2048;
  std::string Out(Page, 0);
  Out.replace(0, 8, "ANDROID!");
  nativePut(Out, 8, Kernel.size(), 4);
  nativePut(Out, 40, Version, 4);
  if (Version < 3) {
    nativePut(Out, 36, Page, 4);
    if (Version)
      nativePut(Out, 1644, Version == 1 ? 1648 : 1660, 4);
  } else {
    nativePut(Out, 20, Version == 3 ? 1580 : 1584, 4);
  }
  Out += Kernel.str();
  Out.resize((Out.size() + Page - 1) / Page * Page);
  // A second valid-looking payload must not be part of the kernel.
  Out += gzipImage();
  return Out;
}

constexpr unsigned PESection = 0x40 + 24 + 0xf0;

std::string efi(llvm::StringRef Body, uint16_t Machine,
                llvm::StringRef Section = ".linux") {
  std::string File(512, 0);
  File.replace(0, 2, "MZ");
  nativePut(File, 60, 0x40, 4);
  File.replace(0x40, 2, "PE");
  nativePut(File, 0x44, Machine, 2);
  nativePut(File, 0x46, 1, 2);
  nativePut(File, 0x54, 0xf0, 2);
  nativePut(File, 0x58,
            Machine == llvm::COFF::IMAGE_FILE_MACHINE_I386 ? 0x10b : 0x20b, 2);
  nativePut(File, 0x58 + 60, 512, 4);
  nativePut(File, 0x58 + 68, llvm::COFF::IMAGE_SUBSYSTEM_EFI_APPLICATION, 2);
  File.replace(PESection, Section.size(), Section.str());
  nativePut(File, PESection + 8, Body.size(), 4);
  nativePut(File, PESection + 12, 4096, 4);
  nativePut(File, PESection + 16, (Body.size() + 511) & ~size_t(511), 4);
  nativePut(File, PESection + 20, 512, 4);
  File += Body.str();
  File.resize((File.size() + 511) & ~size_t(511));
  return File;
}

std::string zboot(llvm::StringRef Body, llvm::StringRef Compression) {
  std::string Stub(128, 0);
  Stub += Body.str();
  if (Compression != "gzip") {
    const size_t Size = Stub.size();
    Stub.resize(Size + 4);
    nativePut(Stub, Size, armImage().size(), 4);
  }
  auto File = efi(Stub, llvm::COFF::IMAGE_FILE_MACHINE_ARM64, ".text");
  File.replace(4, 4, "zimg");
  nativePut(File, 8, 512 + 128, 4);
  nativePut(File, 12, Body.size(), 4);
  File.replace(24, Compression.size(), Compression.str());
  return File;
}

llvm::Expected<BinaryImage> captured(llvm::StringRef File) {
  return loadBinaryBuffer({File, "in-memory"});
}

void refuses(llvm::StringRef File, llvm::StringRef Reason) {
  auto Image = captured(File);
  ASSERT_FALSE(bool(Image));
  const auto Error = llvm::toString(Image.takeError());
  EXPECT_TRUE(llvm::StringRef(Error).contains(Reason)) << Error;
}

// A stored deflate block lets the marker text occur literally within the
// member, independently of the loader's gzip implementation.
std::string embeddedConfig(llvm::StringRef Text) {
  auto Member = llvm::fromHex("1f8b08000000000000ff0100000000");
  nativePut(Member, 11, Text.size(), 2);
  nativePut(Member, 13, ~Text.size(), 2);
  Member.append(Text.str());
  Member.resize(Member.size() + 8);
  nativePut(Member, Member.size() - 8,
            llvm::crc32(llvm::arrayRefFromStringRef(Text)), 4);
  nativePut(Member, Member.size() - 4, Text.size(), 4);
  return "IKCFG_ST" + Member + "IKCFG_ED";
}

TEST(LinuxBoot, Arm64HeaderFieldsComeFromTheDecodedImage) {
  for (uint64_t Code = 0; Code != 4; ++Code) {
    auto Body = armImage();
    nativePut(Body, 8, 0x80000, 8);
    nativePut(Body, 16, 0x10000, 8);
    nativePut(Body, 24, (Code << 1) | 8, 8);
    auto Image = captured(android(4, lz4(Body)));
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto H = linuxArm64ImageHeader(*Image);
    ASSERT_TRUE(H);
    EXPECT_EQ(H->TextOffset, 0x80000u);
    EXPECT_EQ(H->ImageSize, 0x10000u);
    EXPECT_FALSE(H->bigEndian());
    EXPECT_FALSE(H->nearDRAMBase());
    const uint32_t Sizes[] = {0, 4096, 16384, 65536};
    EXPECT_EQ(H->PageSize.value_or(0), Sizes[Code]);
    EXPECT_EQ(H->PageSize.has_value(), Code != 0);
    Image->Raw.resize(63);
    EXPECT_FALSE(linuxArm64ImageHeader(*Image));
  }
  auto Image = llvm::cantFail(captured(android(3, armImage())));
  auto H = linuxArm64ImageHeader(Image);
  ASSERT_TRUE(H);
  EXPECT_TRUE(H->nearDRAMBase());
  EXPECT_FALSE(H->PageSize);
  Image.Arch = Arch::X64;
  EXPECT_FALSE(linuxArm64ImageHeader(Image));
}

TEST(LinuxBoot, EmbeddedConfigurationStaysInsideTheDecodedKernel) {
  const std::string Text =
      "# kernel\nCONFIG_ARM64=y\nCONFIG_IKCONFIG=y\nCONFIG_USB=m\n"
      "CONFIG_LOCALVERSION=\"IKCFG_ED=IKCFG_ST\"\n# CONFIG_SMP is not set\n";
  auto Body = armImage() + embeddedConfig(Text);
  auto Wrapped = android(4, lz4(Body)) + embeddedConfig(Text);
  auto Image = captured(Wrapped);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto C = readLinuxKernelConfig(*Image);
  ASSERT_TRUE(bool(C)) << llvm::toString(C.takeError());
  ASSERT_TRUE(*C);
  EXPECT_EQ((*C)->Text, Text);
  EXPECT_EQ((*C)->GzipOffset, 136u);
  EXPECT_EQ((*C)->GzipSize, Text.size() + 23);
  EXPECT_EQ((*C)->Options.size(), 5u);
  EXPECT_EQ((*C)->Options.lookup("CONFIG_USB"), "m");
  EXPECT_EQ((*C)->Options.lookup("CONFIG_SMP"), "n");
  EXPECT_EQ((*C)->Options.lookup("CONFIG_LOCALVERSION"),
            "\"IKCFG_ED=IKCFG_ST\"");
  EXPECT_FALSE((*C)->Options.contains("CONFIG_MODULES"));
  auto Plain =
      llvm::cantFail(captured(android(3, armImage()) + embeddedConfig(Text)));
  EXPECT_FALSE(llvm::cantFail(readLinuxKernelConfig(Plain)));
}

std::string banner(llvm::StringRef Release, llvm::StringRef Version) {
  return "Linux version " + Release.str() + " (builder@work) (cc) " +
         Version.str() + '\n' + '\0';
}

std::string uts(llvm::StringRef Release, llvm::StringRef Version,
                llvm::StringRef Machine = "aarch64",
                llvm::StringRef Host = "node") {
  std::string Result;
  const llvm::StringRef Fields[]{"Linux", Host,    Release,
                                 Version, Machine, "domain"};
  for (auto Field : Fields) {
    auto Bytes = Field.str();
    Bytes.resize(65);
    Result += Bytes;
  }
  return Result;
}

TEST(LinuxBoot, KernelIdentityNeedsMatchingBannerAndInitialNamespace) {
  const std::string R = "6.1.78-android14-9-foo", V = "#43 SMP";
  auto Read = [](const std::string &Records) {
    return readLinuxKernelBuild(
        llvm::cantFail(captured(android(4, armImage() + Records))));
  };
  const auto B = banner(R, V), U = uts(R, V);
  auto Info = Read(B + U + B + U);
  ASSERT_TRUE(Info);
  EXPECT_EQ(Info->Release, R);
  EXPECT_EQ(Info->Version, V);
  EXPECT_EQ(Info->NodeName, "node");
  EXPECT_EQ(Info->DomainName, "domain");
  EXPECT_EQ(Info->Machine, "aarch64");
  EXPECT_EQ(Info->AndroidBranch, "android14-6.1");
  EXPECT_EQ(Info->KMIVersion, "6.1-android14-9");
  EXPECT_FALSE(Read(B));
  EXPECT_FALSE(Read(U));
  EXPECT_FALSE(Read(B + uts(R, V, "x86_64")));
  EXPECT_FALSE(Read(B + uts(R, "#4")));
  EXPECT_FALSE(Read(B + uts(R + "-other", V)));
  EXPECT_FALSE(Read(B + U.substr(0, U.size() - 1)));
  auto Malformed = U;
  Malformed[27] = 'x';
  EXPECT_FALSE(Read(B + Malformed));
  EXPECT_FALSE(Read(B + U + uts(R, V, "aarch64", "other")));
  EXPECT_FALSE(Read(B + U + banner(R, "#44") + uts(R, "#44")));
  EXPECT_FALSE(readLinuxKernelBuild(
      llvm::cantFail(captured(android(3, armImage() + B) + U))));
}

TEST(LinuxBoot, ProcVersionNeedsTheLinkedFormatAndMatchedBuild) {
  const std::string R = "6.12.3", V = "#42 SMP";
  auto Read = [](const std::string &Records) {
    return readLinuxKernelBuild(
        llvm::cantFail(captured(android(4, armImage() + Records))));
  };
  const auto Format =
      std::string("%s version %s (builder@work) (cc) %s\n") + '\0';
  const auto Record = banner(R, V + " (distribution 42.0)") + uts(R, V);
  auto Info = Read(Format + Record + Format);
  ASSERT_TRUE(Info);
  EXPECT_EQ(Info->ProcVersion,
            "Linux version 6.12.3 (builder@work) (cc) #42 SMP\n");
  for (auto Format : {"", "%s version %s (other) (cc) %s\n",
                      "%s version %s (builder@work) (cc) %s",
                      "%s version %s (%s) (cc) %s\n"}) {
    auto Incomplete = Read(Record + Format + '\0');
    ASSERT_TRUE(Incomplete);
    EXPECT_TRUE(Incomplete->ProcVersion.empty());
  }
  auto Other = Record + Format;
  for (auto At = Other.find("builder"); At != std::string::npos;
       At = Other.find("builder", At + 7))
    Other.replace(At, 7, "another");
  Info = Read(Record + Format + Other);
  ASSERT_TRUE(Info);
  EXPECT_TRUE(Info->ProcVersion.empty());
}

TEST(LinuxBoot, BuildIdentitySeparatesWeakRecordsAndAndroidReleaseNames) {
  for (const std::string R :
       {"6.1.0-50-arm64", "6.1.0-android14-not-a-kmi", "6.1.0-android14-11x",
        "6.1.0-local-android14-2"}) {
    const auto Body = armImage() + banner(R, "# SMP") + uts(R, "# SMP") +
                      banner(R, "#1 SMP (package 1.0)") + uts(R, "#1 SMP");
    auto Image = llvm::cantFail(captured(android(3, Body)));
    auto Info = readLinuxKernelBuild(Image);
    ASSERT_TRUE(Info);
    EXPECT_EQ(Info->Version, "#1 SMP");
    EXPECT_TRUE(Info->AndroidBranch.empty());
    EXPECT_TRUE(Info->KMIVersion.empty());
    Image.IsRelocatable = true;
    EXPECT_FALSE(readLinuxKernelBuild(Image));
  }
}

TEST(LinuxBoot, LinkedX86BannerSelectsTheFinalMappedNamespace) {
  const std::string R = "7.0.0-44-generic", V = "#44-Ubuntu SMP";
  const auto Early = banner(R, "#1 SMP");
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.LinuxContainer = std::make_shared<LinuxKernelContainer>();
  auto Add = [&](const char *Name, uint64_t VA, const std::string &Bytes,
                 SegmentFlags Flags) {
    auto &Load = Image.Segments.emplace_back();
    Load.Flags = SegmentFlags::Readable | Flags;
    Load.VA = VA;
    Load.Size = Load.FileSz = Bytes.size();
    Load.FileOff = Image.Raw.size();
    Load.Data.assign(Bytes.begin(), Bytes.end());
    Image.Raw.insert(Image.Raw.end(), Bytes.begin(), Bytes.end());
    auto &S = Image.Sections.emplace_back();
    S.Name = Name;
    S.Type = llvm::ELF::SHT_PROGBITS;
    S.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    S.FileOff = Load.FileOff;
    S.VA = VA;
    S.Size = S.FileSz = Bytes.size();
  };
  Add(".rodata", 0x1000, Early + banner(R, V + " (Ubuntu 7.0.0-44.44)"),
      SegmentFlags::Executable);
  Add(".data", 0x2000, uts(R, "#1 SMP", "x86_64") + uts(R, V, "x86_64"),
      SegmentFlags::Writable);
  Image.Sections.back().Flags = SegmentFlags::Readable |
                                SegmentFlags::Writable |
                                SegmentFlags::Executable;
  EXPECT_FALSE(readLinuxKernelBuild(Image));
  Image.addSymbol("linux_banner", 0x1000 + Early.size());
  auto Build = readLinuxKernelBuild(Image);
  ASSERT_TRUE(Build);
  EXPECT_EQ(Build->Version, V);
  EXPECT_EQ(Build->Machine, "x86_64");
  Image.Segments.back().Flags = Image.Sections.back().Flags;
  EXPECT_FALSE(readLinuxKernelBuild(Image));
  Image.Segments.back().Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Image.addSymbol("linux_banner", 0x1000);
  EXPECT_FALSE(readLinuxKernelBuild(Image));
}

TEST(LinuxBoot, X86MergedRodataRequiresAnExactReadOnlyLoad) {
  const std::string Text = "CONFIG_X86_64=y\nCONFIG_IKCONFIG=y\n";
  const auto Record = embeddedConfig(Text);
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.LinuxContainer = std::make_shared<LinuxKernelContainer>();
  Image.Raw.assign(32, 0);
  Image.Raw.insert(Image.Raw.end(), Record.begin(), Record.end());
  auto &Load = Image.Segments.emplace_back();
  Load.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Load.VA = 0xffffffff81000000ULL;
  Load.Size = Load.FileSz = Image.Raw.size();
  Load.Data = Image.Raw;
  auto &S = Image.Sections.emplace_back();
  S.Name = ".rodata";
  S.Type = llvm::ELF::SHT_PROGBITS;
  S.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  S.FileOff = 32;
  S.VA = Load.VA + S.FileOff;
  S.Size = S.FileSz = Record.size();
  auto Config = llvm::cantFail(readLinuxKernelConfig(Image));
  ASSERT_TRUE(Config);
  EXPECT_EQ(Config->Text, Text);
  --S.VA;
  EXPECT_FALSE(llvm::cantFail(readLinuxKernelConfig(Image)));
  ++S.VA;
  --Load.FileSz;
  EXPECT_FALSE(llvm::cantFail(readLinuxKernelConfig(Image)));
  ++Load.FileSz;
  S.Flags = SegmentFlags::Readable;
  Load.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  EXPECT_FALSE(llvm::cantFail(readLinuxKernelConfig(Image)));
}

TEST(LinuxBoot, InvalidIKCONFIGDoesNotInvalidateOtherKernelMetadata) {
  auto Check = [&](std::string Bytes, llvm::StringRef Reason) {
    auto Image = captured(android(4, armImage() + Bytes));
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_TRUE(Image->LinuxContainer);
    auto C = readLinuxKernelConfig(*Image);
    ASSERT_FALSE(bool(C));
    const auto Message = llvm::toString(C.takeError());
    EXPECT_TRUE(llvm::StringRef(Message).contains(Reason)) << Message;
  };
  const std::string Text = "CONFIG_ARM64=y\nCONFIG_IKCONFIG=y\n";
  auto Good = embeddedConfig(Text);
  auto Bad = Good;
  Bad[Bad.size() - 16] ^= 1;
  Check(Bad, "gzip");
  Check(Good.substr(0, Good.size() - 1), "end marker");
  Check(Good + Good, "ambiguous");
  Check(embeddedConfig(Text + "CONFIG_ARM64=y\n"), "duplicate");
  Check(embeddedConfig(Text + "CONFIG_X86_64=y\n"), "architecture");
  Check(embeddedConfig("CONFIG_ARM64=y\nCONFIG_IKCONFIG=m\n"), "storage");
  Check(embeddedConfig(Text + "CONFIG_BAD-OPTION=y\n"), "option name");
  Check(embeddedConfig(Text + std::string("# \0\n", 4)), "text");
}

TEST(LinuxBoot, ConfigModuleRequiresDeclaredNameAndAllocatedReadOnlyData) {
  const std::string Text = "CONFIG_X86_64=y\nCONFIG_IKCONFIG=m\n";
  const auto Record = embeddedConfig(Text);
  constexpr auto Names = llvm::StringLiteral::withInnerNUL(
      "\0.text\0.rodata\0.modinfo\0.gnu.linkonce.this_module\0.shstrtab\0");
  constexpr auto Info =
      llvm::StringLiteral::withInnerNUL("vermagic=6.1\0name=configs\0");
  auto B = web::test::nativeELF().substr(0, 24);
  B.resize(512 + 6 * 64);
  nativePut(B, 16, 1, 2);
  nativePut(B, 40, 512, 8);
  nativePut(B, 52, 64, 2);
  nativePut(B, 58, 64, 2);
  nativePut(B, 60, 6, 2);
  nativePut(B, 62, 5, 2);
  B[64] = char(0xc3);
  B.replace(80, Info.size(), Info.str());
  B.replace(160, Names.size(), Names.str());
  B.replace(256, Record.size(), Record);
  auto Add = [&](unsigned I, llvm::StringRef Name, unsigned Flags,
                 unsigned Offset, unsigned Size) {
    const size_t At = 512 + 64 * I;
    nativePut(B, At, Names.find(Name), 4);
    nativePut(B, At + 4, I == 5 ? 3 : 1, 4);
    nativePut(B, At + 8, Flags, 8);
    nativePut(B, At + 24, Offset, 8);
    nativePut(B, At + 32, Size, 8);
    nativePut(B, At + 48, 8, 8);
  };
  Add(1, ".text", 6, 64, 1);
  Add(2, ".rodata", 2, 256, Record.size());
  Add(3, ".modinfo", 2, 80, Info.size());
  Add(4, ".gnu.linkonce.this_module", 3, 128, 8);
  Add(5, ".shstrtab", 0, 160, Names.size());
  for (const auto &Input : {B, lz4(B)}) {
    auto Image = captured(Input);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto Config = readLinuxKernelConfig(*Image);
    ASSERT_TRUE(bool(Config)) << llvm::toString(Config.takeError());
    ASSERT_TRUE(*Config);
    EXPECT_EQ((*Config)->Text, Text);
    EXPECT_EQ((*Config)->GzipOffset, 264u);
  }
  for (unsigned Flags : {0u, 3u, 6u}) {
    Add(2, ".rodata", Flags, 256, Record.size());
    auto Image = llvm::cantFail(captured(B));
    EXPECT_FALSE(llvm::cantFail(readLinuxKernelConfig(Image)));
  }
  Add(2, ".rodata", 2, 256, Record.size());
  B[80 + Info.find("configs")] = 'x';
  auto Other = llvm::cantFail(captured(B));
  EXPECT_FALSE(llvm::cantFail(readLinuxKernelConfig(Other)));
  constexpr auto Duplicates = llvm::StringLiteral::withInnerNUL(
      "name=configs\0depends=one\0depends=two\0depends=\0");
  for (auto &S : Other.Sections)
    if (S.Name == ".modinfo") {
      S.Data.insert(S.Data.end(), Duplicates.begin(), Duplicates.end());
      S.FileSz = S.Size = S.Data.size();
    }
  auto M = linuxModuleInfo(Other);
  ASSERT_TRUE(M);
  EXPECT_TRUE(M->Name.empty());
  EXPECT_FALSE(M->Dependencies);
  EXPECT_FALSE(llvm::cantFail(readLinuxKernelConfig(Other)));
}

// Root node with one four-byte model property and the string "model".
static std::string appendedTree() {
  return llvm::fromHex("d00dfeed0000005e000000380000005800000028"
                       "0000001100000010000000000000000600000020"
                       "00000000000000000000000000000000"
                       "00000001000000000000000300000004000000006f6e6500"
                       "00000002000000096d6f64656c00");
}

// Python lz4.frame with block and content checksums. The two-block version
// uses a match into the preceding block immediately after the arm64 header.
static std::string framedImage(bool Linked = false) {
  if (Linked)
    return llvm::fromHex(
        "04224d185c4080000000000000003c19000000581000001400010018100d000f02"
        "00078041524d64000000007e29ad2b120000004fc0035fd62600070f02000a5000"
        "00000000f7e2cd1800000000abcc5b61");
  return llvm::fromHex(
      "04224d187c4080000000000000002128000000581000001400010018100d000f02"
      "00074041524d641e0040c0035fd608000f020020500000000000d7bee63f000000"
      "00abcc5b61");
}

TEST(LinuxBoot, LZ4FrameChecksHeaderBlocksContentAndBoundaries) {
  const auto Body = framedImage();
  for (auto At : {4, 5, 6, 14, 15, 22, 59, 63, 67}) {
    auto Bad = Body;
    Bad[At] ^= 1;
    SCOPED_TRACE(At);
    refuses(android(1, Bad + appendedTree()), "lz4");
  }
  auto Independent = framedImage(true);
  Independent[4] = Body[4];
  Independent[14] = Body[14];
  refuses(android(1, Independent), "lz4");
  for (auto End : {5u, 14u, 15u, 18u, 52u, 62u, 66u, 70u})
    refuses(android(1, Body.substr(0, End)), "lz4");
  auto Stored = llvm::fromHex("04224d186440a780000080") + armImage() +
                llvm::fromHex("00000000abcc5b61");
  auto Image = captured(Stored);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(llvm::toStringRef(Image->Raw), armImage());
  Stored[12] ^= 1;
  refuses(android(0, Stored), "lz4");
}

TEST(LinuxBoot, AndroidLZ4FramesAndLegacyBlocksCanPrecedeTrees) {
  const auto Legacy = lz4(armImage());
  const auto Size = llvm::fromHex("80000000");
  const auto Zero = std::string(4, 0);
  const auto Tree = appendedTree();
  for (const auto &Member : {framedImage(), framedImage(true), Legacy,
                             Legacy + Size, Legacy + Zero}) {
    SCOPED_TRACE(Member.size());
    const auto Payload = Member + Tree + Tree;
    for (const auto &File :
         {Member, Payload, android(0, Payload), android(1, Payload)}) {
      auto Image = captured(File);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->LinuxContainer);
      const auto &Info = *Image->LinuxContainer;
      EXPECT_EQ(Info.Compression, Member[0] == 4 ? "lz4-frame" : "lz4-legacy");
      EXPECT_EQ(Info.PayloadSize, Member.size());
      EXPECT_EQ(llvm::toStringRef(Image->Raw), armImage());
      EXPECT_EQ(Image->InputFileSHA256,
                llvm::SHA256::hash(llvm::arrayRefFromStringRef(File)));
    }
    for (unsigned Version : {2u, 3u, 4u})
      refuses(android(Version, Payload), "lz4");
    for (const auto &Tail :
         {Tree + "x", Tree.substr(0, 39), "x" + Tree, framedImage() + Tree})
      refuses(android(1, Member + Tail), "lz4");
  }
  refuses(android(1, Legacy + llvm::fromHex("81000000") + Tree), "lz4");
  refuses(android(1, Legacy + Zero + Zero + Tree), "lz4");
}

TEST(LinuxBoot, LegacyGzipDeviceTreesAreOutsideTheKernel) {
  auto Compressed = gzipImage();
  auto Tree = appendedTree();
  for (const auto &Payload : {Compressed + Tree, Compressed + Tree + Tree}) {
    for (const auto &File :
         {Payload, android(0, Payload), android(1, Payload)}) {
      auto Image = captured(File);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->LinuxContainer);
      const auto &Info = *Image->LinuxContainer;
      EXPECT_EQ(Info.PayloadSize, Compressed.size());
      EXPECT_EQ(Info.KernelSize, armImage().size());
      EXPECT_EQ(llvm::toStringRef(Image->Raw), armImage());
      EXPECT_EQ(Info.KernelSHA256,
                llvm::SHA256::hash(llvm::arrayRefFromStringRef(armImage())));
      EXPECT_EQ(Image->InputFileSHA256,
                llvm::SHA256::hash(llvm::arrayRefFromStringRef(File)));
    }
    for (unsigned Version : {2u, 3u, 4u})
      refuses(android(Version, Payload), "gzip");
  }
}

TEST(LinuxBoot, AppendedDeviceTreesRequireCompleteFraming) {
  const auto Tree = appendedTree();
  auto Reject = [&](const std::string &Suffix) {
    refuses(android(1, gzipImage() + Suffix), "gzip");
  };
  Reject("x" + Tree);
  Reject(Tree + "x");
  Reject(Tree + Tree.substr(0, Tree.size() - 1));
  Reject(gzipImage() + Tree);
  for (auto At :
       {0, 7, 11, 15, 19, 23, 27, 35, 39, 47, 59, 60, 67, 71, 75, 83, 87, 93}) {
    auto Bad = Tree;
    Bad[At] = char(0xff);
    SCOPED_TRACE(At);
    Reject(Bad);
  }
  std::string TooMany;
  for (unsigned I = 0; I != 257; ++I)
    TooMany += Tree;
  Reject(TooMany);
}

TEST(LinuxBoot, AndroidVersionsUseOnlyTheirDeclaredKernel) {
  for (unsigned Version = 0; Version <= 4; ++Version) {
    SCOPED_TRACE(Version);
    for (const auto &Kernel : {armImage(), gzipImage(), lz4(armImage())}) {
      const auto File = android(Version, Kernel);
      auto Image = captured(File);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->LinuxContainer);
      const auto &Info = *Image->LinuxContainer;
      EXPECT_EQ(Info.AndroidHeaderVersion, Version);
      EXPECT_EQ(Info.PayloadOffset, Version >= 3 ? 4096u : 2048u);
      EXPECT_EQ(Info.PayloadSize, Kernel.size());
      EXPECT_EQ(Info.KernelSize, 128u);
      EXPECT_EQ(llvm::toStringRef(Image->Raw), armImage());
      EXPECT_EQ(Image->Arch, Arch::AArch64);
      EXPECT_EQ(identifyImageProfile(*Image).Domain, ImageDomain::Kernel);
      EXPECT_EQ(identifyImageProfile(*Image).System, ImageSystem::Android);
      EXPECT_EQ(Info.KernelSHA256,
                llvm::SHA256::hash(llvm::arrayRefFromStringRef(armImage())));
      EXPECT_EQ(Image->InputFileSHA256,
                llvm::SHA256::hash(llvm::arrayRefFromStringRef(File)));
    }
  }
}

TEST(LinuxBoot, UnifiedImageAndZbootKeepOffsetsRelativeToOriginalFile) {
  for (bool Unified : {false, true}) {
    for (const auto &[Tag, Body] :
         {std::pair{"gzip", gzipImage()}, std::pair{"lz4", lz4(armImage())}}) {
      SCOPED_TRACE(Tag);
      auto File = zboot(Body, Tag);
      if (Unified)
        File = efi(File, llvm::COFF::IMAGE_FILE_MACHINE_ARM64);
      File += gzipImage();
      auto Image = captured(File);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->LinuxContainer);
      const auto &K = *Image->LinuxContainer;
      EXPECT_EQ(K.UnifiedKernelImage, Unified);
      EXPECT_TRUE(K.EFIZboot);
      EXPECT_EQ(K.InitrdSize, 0u);
      EXPECT_EQ(K.PayloadOffset, (Unified ? 1024u : 512u) + 128u);
      EXPECT_EQ(K.PayloadSize, Body.size());
      EXPECT_EQ(File.substr(K.PayloadOffset, K.PayloadSize), Body);
      EXPECT_EQ(llvm::toStringRef(Image->Raw), armImage());
      EXPECT_EQ(identifyImageProfile(*Image).Domain, ImageDomain::Kernel);
      EXPECT_EQ(K.KernelSHA256,
                llvm::SHA256::hash(llvm::arrayRefFromStringRef(armImage())));
      EXPECT_EQ(Image->InputFileSHA256,
                llvm::SHA256::hash(llvm::arrayRefFromStringRef(File)));
    }
  }
}

TEST(LinuxBoot, UnifiedImageUsesItsFileExtentAndArchitecture) {
  using namespace llvm::COFF;
  const auto File = efi(armImage(), IMAGE_FILE_MACHINE_ARM64);
  auto Image = captured(File);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  ASSERT_TRUE(Image->LinuxContainer);
  EXPECT_TRUE(Image->LinuxContainer->UnifiedKernelImage);
  EXPECT_FALSE(Image->LinuxContainer->EFIZboot);
  EXPECT_EQ(llvm::toStringRef(Image->Raw), armImage());
  auto Row = LinuxBootLoader::identify(llvm::arrayRefFromStringRef(File));
  EXPECT_TRUE(Row.Loadable);
  EXPECT_EQ(Row.TheArch, Arch::AArch64);
  EXPECT_TRUE(
      llvm::StringRef(Row.Description).contains("Unified Kernel Image"));

  auto Boot = bzImage(web::test::nativeELF());
  auto X64 = captured(efi(Boot, IMAGE_FILE_MACHINE_AMD64));
  ASSERT_TRUE(bool(X64)) << llvm::toString(X64.takeError());
  ASSERT_TRUE(X64->LinuxContainer);
  EXPECT_EQ(X64->LinuxContainer->X86Protocol, 0x20c);
  EXPECT_EQ(X64->LinuxContainer->PayloadOffset, 512 + 5 * 512 + 32u);
  EXPECT_EQ(X64->Arch, Arch::X64);
  refuses(efi(Boot, IMAGE_FILE_MACHINE_ARM64), "incompatible kernel");
  refuses(efi(armImage(), IMAGE_FILE_MACHINE_AMD64), "incompatible kernel");
  refuses(efi(zboot(gzipImage(), "gzip"), IMAGE_FILE_MACHINE_AMD64),
          "arm64 application");
  refuses(efi(File, IMAGE_FILE_MACHINE_ARM64), "expected an arm64 Image");
}

TEST(LinuxBoot, UnifiedInitrdIsSeparateFromPaddingKernelAndOverlay) {
  using namespace llvm::COFF;
  constexpr auto Second = PESection + 40;
  for (bool ARM : {true, false}) {
    auto File =
        ARM ? efi(zboot(gzipImage(), "gzip"), IMAGE_FILE_MACHINE_ARM64)
            : efi(bzImage(web::test::nativeELF()), IMAGE_FILE_MACHINE_AMD64);
    const size_t Start = File.size();
    nativePut(File, 0x46, 2, 2);
    File.replace(Second, 7, ".initrd");
    nativePut(File, Second + 8, 6, 4);
    nativePut(File, Second + 12, 0x10000, 4);
    nativePut(File, Second + 16, 512, 4);
    nativePut(File, Second + 20, Start, 4);
    File += "070701";
    File.resize(Start + 512, 'p');
    for (bool Wrapped : {false, true}) {
      const auto Input = (Wrapped ? android(4, File) : File) + "overlay";
      auto Image = captured(Input);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->LinuxContainer);
      const auto &K = *Image->LinuxContainer;
      EXPECT_EQ(K.InitrdOffset, Start + (Wrapped ? 4096 : 0));
      EXPECT_EQ(K.InitrdSize, 6u);
      EXPECT_EQ(Input.substr(K.InitrdOffset, K.InitrdSize), "070701");
      EXPECT_LT(K.PayloadOffset, K.InitrdOffset);
      EXPECT_LE(K.PayloadOffset + K.PayloadSize, K.InitrdOffset);
      EXPECT_EQ(K.EFIZboot, ARM);
      EXPECT_EQ(Image->InputFileSHA256,
                llvm::SHA256::hash(llvm::arrayRefFromStringRef(Input)));
    }
    refuses(File.substr(0, File.size() - 1), "invalid .initrd section");
    auto Broken = File;
    nativePut(Broken, Second + 8, 513, 4);
    refuses(Broken, "invalid .initrd section");
    nativePut(Broken, Second + 20, 512, 4);
    refuses(Broken, "invalid .linux section");
    nativePut(File, 0x46, 3, 2);
    File.replace(Second + 40, 7, ".initrd");
    refuses(File, "multiple .initrd sections");
    File.replace(Second + 40, 8, ".profile");
    auto Shared = captured(File);
    ASSERT_TRUE(bool(Shared)) << llvm::toString(Shared.takeError());
    ASSERT_TRUE(Shared->LinuxContainer);
    EXPECT_EQ(Shared->LinuxContainer->InitrdSize, 0u);
  }
}

TEST(LinuxBoot, EFIRangesRejectAmbiguousTruncatedAndAliasedPayloads) {
  using namespace llvm::COFF;
  auto File = efi(armImage(), IMAGE_FILE_MACHINE_ARM64);
  auto Captured = [&](const std::string &S) {
    return LinuxBootLoader::recognizes(llvm::arrayRefFromStringRef(S));
  };
  EXPECT_TRUE(Captured(File));
  EXPECT_FALSE(Captured(efi(armImage(), IMAGE_FILE_MACHINE_ARM64, ".text")));
  auto Application = File;
  nativePut(Application, 0x58 + 68, IMAGE_SUBSYSTEM_WINDOWS_CUI, 2);
  EXPECT_FALSE(Captured(Application));
  for (const auto &[Field, Value] : {std::pair{8u, 0u},
                                     {8u, 513u},
                                     {16u, 127u},
                                     {20u, 64u},
                                     {20u, UINT32_MAX}}) {
    auto Broken = File;
    nativePut(Broken, PESection + Field, Value, 4);
    refuses(Broken, "invalid .linux section");
  }
  refuses(File.substr(0, File.size() - 1), "invalid .linux section");
  nativePut(File, 0x46, 2, 2);
  File.replace(PESection + 40, 40, File.substr(PESection, 40));
  refuses(File, "multiple .linux sections");
  File.replace(PESection + 40, 6, ".sbatx");
  refuses(File, "invalid .linux section");

  auto Body = lz4(armImage());
  auto Stub = zboot(Body, "lz4");
  auto Bad = Stub;
  nativePut(Bad, 12, UINT32_MAX, 4);
  refuses(Bad, "payload range");
  Bad = Stub;
  nativePut(Bad, PESection + 8, 128 + Body.size(), 4);
  refuses(Bad, "payload section");
  nativePut(Stub, 640 + Body.size(), 127, 4);
  refuses(Stub, "lz4");
  refuses(zboot(gzipImage(), "zstd"), "compression type");
  refuses(zboot(gzipImage(), std::string(32, 'a')), "compression type");
}

TEST(LinuxBoot, ZbootZstandardUsesExternalLengthAndChecksFrame) {
  auto Body = llvm::fromHex(
      "28b52ffd0000ed0000781000001400100041524d64c0035fd60500000780c952"
      "01011ecc012d");
  for (auto Tag : {"zstd", "zstd22"}) {
    auto File = zboot(Body, Tag);
    auto Image = captured(File);
    if (!Image) {
      auto Error = llvm::toString(Image.takeError());
      if (llvm::StringRef(Error).contains("this build lacks"))
        GTEST_SKIP() << Error;
      FAIL() << Error;
    }
    EXPECT_EQ(llvm::toStringRef(Image->Raw), armImage());
    nativePut(File, 640 + Body.size(), 0, 4);
    refuses(File, "expanded kernel length");
    nativePut(File, 640 + Body.size(), 129, 4);
    refuses(File, "zstd");
  }
}

TEST(LinuxBoot, FileAndMemoryAgreeWithoutAnExtensionOrAdjacentFiles) {
  llvm::SmallString<128> Path;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("linux-kernel", "bin", Path));
  llvm::FileRemover Remove(Path);
  for (const auto &Input :
       {gzipImage(), lz4(armImage()), android(4, gzipImage()),
        bzImage(web::test::nativeELF())}) {
    std::ofstream File(Path.str().str(), std::ios::binary);
    File.write(Input.data(), Input.size());
    File.close();
    ASSERT_TRUE(File);
    auto Rows = identifyFile(Path.str().str());
    ASSERT_GE(Rows.size(), 2u);
    EXPECT_EQ(Rows.front().Row, LoadRow::LinuxBoot);
    ASSERT_TRUE(Rows.front().Loadable) << Rows.front().Reason;
    auto Loaded = loadBinary(Path.str().str());
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    auto Captured = captured(Input);
    ASSERT_TRUE(bool(Captured)) << llvm::toString(Captured.takeError());
    EXPECT_EQ(Loaded->Arch, Rows.front().TheArch);
    EXPECT_EQ(Loaded->Raw, Captured->Raw);
    EXPECT_EQ(Loaded->Entry, Captured->Entry);
    EXPECT_EQ(Loaded->InputFileSHA256, Captured->InputFileSHA256);
    const auto Expected = llvm::StringRef(Input).starts_with("ANDROID!")
                              ? ImageSystem::Android
                              : ImageSystem::Linux;
    EXPECT_EQ(identifyImageProfile(*Loaded).System, Expected);
    EXPECT_EQ(identifyImageProfile(*Captured).System, Expected);
  }
  EXPECT_FALSE(LinuxBootLoader::recognizes(
      llvm::arrayRefFromStringRef(lz4(web::test::nativeELF()))));
}

TEST(LinuxBoot, RejectsCorruptHeadersStreamsAndTrailingData) {
  refuses("ANDROID!", "truncated header");
  auto Input = android(4, armImage());
  nativePut(Input, 40, 5, 4);
  refuses(Input, "unsupported header");
  Input = android(2, armImage());
  nativePut(Input, 36, 2049, 4);
  refuses(Input, "page size");
  Input = android(3, armImage());
  nativePut(Input, 20, 1584, 4);
  refuses(Input, "invalid header");
  Input = android(4, armImage());
  nativePut(Input, 8, UINT32_MAX, 4);
  refuses(Input, "truncated kernel");
  refuses(android(4, ""), "no kernel");
  refuses(android(4, web::test::nativePE()), "expected an arm64 Image");
  auto Bad = gzipImage();
  Bad[Bad.size() - 8] ^= 1;
  refuses(android(4, Bad), "gzip");
  refuses(android(4, gzipImage() + "x"), "gzip");
  Bad = lz4(armImage());
  Bad.pop_back();
  refuses(android(4, Bad), "lz4");
  Bad = lz4(armImage());
  // The first match of a new block cannot refer back to the first block.
  Bad += llvm::fromHex("09000000000100500000000000");
  refuses(android(4, Bad), "lz4");
  refuses(android(4, llvm::fromHex("02214c1803000000000000")), "lz4");
}

TEST(LinuxBoot, LegacyLZ4ChecksTheOptionalLinuxSizeTrailer) {
  auto Body = lz4(armImage());
  Body.resize(Body.size() + 4);
  nativePut(Body, Body.size() - 4, armImage().size(), 4);
  auto Loaded = captured(Body);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  EXPECT_EQ(llvm::toStringRef(Loaded->Raw), armImage());
  Body.back() ^= 1;
  refuses(android(4, Body), "lz4");
}

TEST(LinuxBoot, LegacyLZ4OverlapsCopyTheGrowingMatch) {
  // Independent lz4.block output includes overlapping short-distance copies.
  const auto Body = llvm::fromHex(
      "02214c182a000000581000001400010018100d000f020007cf41524d6400"
      "000000c0035fd62600070f02000a500000000000");
  auto Loaded = captured(Body);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  EXPECT_EQ(llvm::toStringRef(Loaded->Raw), armImage());
  auto Broken = Body;
  nativePut(Broken, 14, 0, 2);
  refuses(android(4, Broken), "lz4");
}

void verifyOptionalStream(llvm::StringRef Hex, llvm::StringRef Name) {
  auto Body = llvm::fromHex(Hex);
  auto Wrapped = captured(android(4, Body));
  if (!Wrapped) {
    auto Error = llvm::toString(Wrapped.takeError());
    if (llvm::StringRef(Error).contains("this build lacks"))
      GTEST_SKIP() << Error;
    FAIL() << Error;
  }
  ASSERT_TRUE(Wrapped->LinuxContainer);
  EXPECT_EQ(Wrapped->LinuxContainer->Compression, Name);
  auto Standalone = captured(Body);
  ASSERT_TRUE(bool(Standalone)) << llvm::toString(Standalone.takeError());
  EXPECT_EQ(llvm::toStringRef(Standalone->Raw), armImage());
  EXPECT_EQ(Standalone->Raw, Wrapped->Raw);
  refuses(android(3, Body + "x"), Name);
  Body.pop_back();
  refuses(android(3, Body), Name);
}

TEST(LinuxBoot, ZstandardWithoutDeclaredContentSize) {
  verifyOptionalStream(
      "28b52ffd0000ed0000781000001400100041524d64c0035fd60500000780c952"
      "01011ecc012d",
      "zstd");
}

TEST(LinuxBoot, XZChecksumAndBoundary) {
  verifyOptionalStream(
      "fd377a585a000004e6d6b4460200210116000000742fe5a3e0007f00195d0008002f"
      "298a1212814b91d09c02b9dd91a6722e498992e6576000000000c2cadcddc059e2"
      "e900013580010000003495b89eb1c467fb020000000004595a",
      "xz");
}

TEST(LinuxBoot, Bzip2Arm64StandaloneAndAndroidImage) {
  // Python bz2.compress(armImage()).
  verifyOptionalStream(
      "425a6839314159265359e5a010c600000b7f0648204400100000402002100084004000"
      "0100200031000006847a8668889cd86870063f661a6d2b39f177245385090e5a010c60",
      "bzip2");
}

TEST(LinuxBoot, X86Bzip2ChecksKbuildLengthAndChecksum) {
  // Python bz2.compress(nativeELF()) followed by the size from Kbuild.
  auto Body = llvm::fromHex(
      "425a68393141592653599eb5509b00003a7edc7a20c000001001416b25156080008010"
      "001000400800200054354f243400c80f4c9a83124683d4c80000ae642014296face6a2"
      "628174499cd8035db1800826453be540020e605f0d8f79f815a8b4344428932dcd13798"
      "72fc5dc914e142427ad5426c000020000");
  auto Image = captured(bzImage(Body));
  if (!Image) {
    auto Error = llvm::toString(Image.takeError());
    if (llvm::StringRef(Error).contains("this build lacks bzip2 support"))
      GTEST_SKIP() << Error;
    FAIL() << Error;
  }
  ASSERT_TRUE(Image->LinuxContainer);
  EXPECT_EQ(Image->LinuxContainer->Compression, "bzip2");
  EXPECT_EQ(llvm::toStringRef(Image->Raw), web::test::nativeELF());
  refuses(bzImage(llvm::StringRef(Body).drop_back(4)), "length");
  Body[Body.size() - 4] = 1;
  refuses(bzImage(Body), "bzip2");
  Body[Body.size() - 4] = 0;
  Body[10] ^= 1; // First block's stored CRC.
  refuses(bzImage(Body), "bzip2");
}

TEST(LinuxBoot, LZMAAloneUsesItsOwnBoundedDecoder) {
  // Python lzma.compress(armImage(), format=lzma.FORMAT_ALONE, preset=4).
  verifyOptionalStream(
      "5d00004000ffffffffffffffff0008002f298a1212814b91d09c02b9dd91a6722e48"
      "d31b6af68b0f7ffffd62e000",
      "lzma");
}

TEST(LinuxBoot, X86LZMAUsesTheKernelSizeAppendedByKbuild) {
  // The same encoder on nativeELF(), followed by its little-endian size.
  auto Body = llvm::fromHex(
      "5d00004000ffffffffffffffff003f914584683d89a6da8acc93e24ee57316b8e552"
      "c2464e5225d28b9c8c00ada7bb32ce8596ece946eab186e3213f472eb159efef4863"
      "7997d7892b28d0612ebee81f9b10c5010bb765029effeed5c80000020000");
  auto Image = captured(bzImage(Body));
  if (!Image) {
    auto Error = llvm::toString(Image.takeError());
    if (llvm::StringRef(Error).contains("this build lacks"))
      GTEST_SKIP() << Error;
    FAIL() << Error;
  }
  EXPECT_EQ(Image->Arch, Arch::X64);
  EXPECT_EQ(llvm::toStringRef(Image->Raw), web::test::nativeELF());
  ASSERT_TRUE(Image->LinuxContainer);
  EXPECT_EQ(Image->LinuxContainer->Compression, "lzma");
  Body[Body.size() - 4] = 1;
  refuses(bzImage(Body), "lzma");
  nativePut(Body, Body.size() - 4, 512, 4);
  nativePut(Body, 1, 1u << 30, 4);
  refuses(bzImage(Body), "lzma");
}

TEST(LinuxBoot, RejectsAnOrdinaryCompressedRelocatableObject) {
  // A valid ET_REL with .text and .shstrtab, without kernel metadata.
  auto Object = web::test::nativeELF().substr(0, 24);
  Object.resize(128 + 3 * 64);
  nativePut(Object, 16, 1, 2); // ET_REL
  nativePut(Object, 40, 128, 8);
  nativePut(Object, 52, 64, 2);
  nativePut(Object, 58, 64, 2);
  nativePut(Object, 60, 3, 2);
  nativePut(Object, 62, 2, 2);
  Object[64] = char(0xc3);
  Object.replace(72, 17, "\0.text\0.shstrtab\0", 17);
  const auto Section = [&](size_t At, unsigned Name, unsigned Type,
                           unsigned Flags, unsigned Offset, unsigned Size) {
    nativePut(Object, At, Name, 4);
    nativePut(Object, At + 4, Type, 4);
    nativePut(Object, At + 8, Flags, 8);
    nativePut(Object, At + 24, Offset, 8);
    nativePut(Object, At + 32, Size, 8);
    nativePut(Object, At + 48, 1, 8);
  };
  Section(192, 1, 1, 6, 64, 1);
  Section(256, 7, 3, 0, 72, 17);
  auto Plain = captured(Object);
  ASSERT_TRUE(bool(Plain)) << llvm::toString(Plain.takeError());
  EXPECT_TRUE(Plain->IsRelocatable);
  refuses(lz4(Object), "Linux module metadata");
}

TEST(LinuxBoot, KernelModuleSectionAddressesDoNotAliasCode) {
  // A GCC link-ordered section can have sh_addr=8, within .text. The
  // module loader places all allocated sections independently of sh_addr.
  constexpr auto Names = llvm::StringLiteral::withInnerNUL(
      "\0.text\0__patchable_function_entries\0.modinfo\0"
      ".gnu.linkonce.this_module\0.shstrtab\0");
  auto B = web::test::nativeELF().substr(0, 24);
  B.resize(256 + 6 * 64);
  nativePut(B, 16, 1, 2);
  nativePut(B, 18, 183, 2); // EM_AARCH64
  nativePut(B, 40, 256, 8);
  nativePut(B, 52, 64, 2);
  nativePut(B, 58, 64, 2);
  nativePut(B, 60, 6, 2);
  nativePut(B, 62, 5, 2);
  B.replace(104, 13, "vermagic=6.1\0", 13);
  B.replace(160, Names.size(), Names.str());
  auto Add = [&](unsigned I, llvm::StringRef Name, unsigned Flags,
                 unsigned Offset, unsigned Size) {
    const size_t At = 256 + 64 * I;
    nativePut(B, At, Names.find(Name), 4);
    nativePut(B, At + 4, I == 5 ? 3 : 1, 4);
    nativePut(B, At + 8, Flags, 8);
    nativePut(B, At + 24, Offset, 8);
    nativePut(B, At + 32, Size, 8);
    nativePut(B, At + 48, 8, 8);
  };
  Add(1, ".text", 6, 64, 32);
  Add(2, "__patchable_function_entries", 0x83, 96, 8);
  nativePut(B, 256 + 2 * 64 + 16, 8, 8);
  nativePut(B, 256 + 2 * 64 + 40, 1, 4);
  Add(3, ".modinfo", 2, 104, 13);
  Add(4, ".gnu.linkonce.this_module", 3, 128, 8);
  Add(5, ".shstrtab", 0, 160, Names.size());
  auto Module = captured(lz4(B));
  ASSERT_TRUE(bool(Module)) << llvm::toString(Module.takeError());
  ASSERT_EQ(Module->Sections.size(), 5u);
  EXPECT_EQ(Module->Sections[0].VA, 0u);
  EXPECT_EQ(Module->Sections[1].VA, 32u);
  EXPECT_EQ(Module->Sections[2].VA, 40u);

  B[160 + Names.find(".gnu.linkonce.this_module")] = '_';
  auto Ordinary = captured(B);
  ASSERT_TRUE(bool(Ordinary)) << llvm::toString(Ordinary.takeError());
  ASSERT_EQ(Ordinary->Sections.size(), 5u);
  EXPECT_EQ(Ordinary->Sections[1].VA, 8u);
  EXPECT_FALSE(linuxModuleInfo(*Ordinary));
}

TEST(LinuxBoot, ModuleReferenceFormsPreserveAddendsAndTargetFlags) {
  using namespace llvm::ELF;
  using Ref = LinuxModuleReference;
  auto X = [](uint32_t Type, int64_t Addend, bool Code) {
    return linuxModuleReference(Arch::X64, Type, Addend, Code);
  };
  auto A = [](uint32_t Type, int64_t Addend, bool Code) {
    return linuxModuleReference(Arch::AArch64, Type, Addend, Code);
  };
  EXPECT_EQ(X(R_X86_64_PLT32, -4, true), Ref::Branch);
  EXPECT_EQ(X(R_X86_64_PLT32, 0, true), Ref::Other);
  EXPECT_EQ(X(R_X86_64_64, 4, false), Ref::Other);
  EXPECT_EQ(X(R_X86_64_PC32, 0, true), Ref::Other);
  EXPECT_EQ(X(R_X86_64_PC32, 0, false), Ref::Address);
  EXPECT_EQ(A(R_AARCH64_CALL26, 0, true), Ref::Branch);
  EXPECT_EQ(A(R_AARCH64_JUMP26, 4, true), Ref::Other);
  EXPECT_EQ(A(R_AARCH64_PREL32, 0, true), Ref::Other);
  EXPECT_EQ(A(R_AARCH64_PREL32, 0, false), Ref::Address);
  EXPECT_EQ(A(R_AARCH64_ADD_ABS_LO12_NC, 0, true), Ref::Address);
  EXPECT_EQ(A(R_AARCH64_LDST32_ABS_LO12_NC, 0, true), Ref::Other);
}

TEST(LinuxBoot, StaticCallTailFlagIsConfinedToTheTrampolineKey) {
  using namespace llvm::ELF;
  using Ref = LinuxModuleReference;
  auto Form = [](LinuxModuleReferenceSite Site, int64_t Addend = 1,
                 uint32_t Type = R_X86_64_PC32, bool Code = false) {
    return linuxModuleReference(Arch::X64, Type, Addend, Code, Site);
  };
  constexpr auto Section = ".static_call_sites";
  constexpr auto Trampoline = "__SCT__cond_resched";
  const LinuxModuleReferenceSite Key{Section, Trampoline, 12, 16};
  EXPECT_EQ(Form(Key), Ref::Address);
  EXPECT_EQ(Form({Section, Trampoline, 4, 8}), Ref::Address);
  EXPECT_EQ(Form(Key, 2), Ref::Other);
  EXPECT_EQ(Form(Key, -1), Ref::Other);
  EXPECT_EQ(Form(Key, 1, R_X86_64_32), Ref::Other);
  EXPECT_EQ(Form(Key, 1, R_X86_64_PC32, true), Ref::Other);
  EXPECT_EQ(Form({".data", Trampoline, 4, 8}), Ref::Other);
  EXPECT_EQ(Form({Section, "__SCT__", 4, 8}), Ref::Other);
  EXPECT_EQ(Form({Section, "other", 4, 8}), Ref::Other);
  EXPECT_EQ(Form({Section, Trampoline, 0, 8}), Ref::Other);
  EXPECT_EQ(Form({Section, Trampoline, 4, 7}), Ref::Other);
  EXPECT_EQ(Form({Section, Trampoline, 12, 8}), Ref::Other);
}

TEST(LinuxBoot, I386ModuleReferencesAndDuplicateSymbolVersions) {
  using namespace llvm::ELF;
  constexpr auto Names = llvm::StringLiteral::withInnerNUL(
      "\0.text\0.data\0.modinfo\0.gnu.linkonce.this_module\0.symtab\0.rel."
      "data\0"
      "__versions\0__version_ext_names\0__version_ext_crcs\0.strtab\0tick\0");
  std::string B(416 + 11 * 40, 0);
  B.replace(0, 7, "\177ELF\1\1\1", 7);
  nativePut(B, 16, ET_REL, 2);
  nativePut(B, 18, EM_386, 2);
  nativePut(B, 20, EV_CURRENT, 4);
  nativePut(B, 32, 416, 4);
  nativePut(B, 40, 52, 2);
  nativePut(B, 46, 40, 2);
  nativePut(B, 48, 11, 2);
  nativePut(B, 50, 10, 2);
  auto Add = [&](unsigned Index, llvm::StringRef Name, unsigned Type,
                 unsigned Flags, unsigned Offset, unsigned Size,
                 unsigned Link = 0, unsigned Info = 0, unsigned Entry = 0) {
    const unsigned At = 416 + Index * 40;
    nativePut(B, At, Names.find(Name), 4);
    nativePut(B, At + 4, Type, 4);
    nativePut(B, At + 8, Flags, 4);
    nativePut(B, At + 16, Offset, 4);
    nativePut(B, At + 20, Size, 4);
    nativePut(B, At + 24, Link, 4);
    nativePut(B, At + 28, Info, 4);
    nativePut(B, At + 32, 4, 4);
    nativePut(B, At + 36, Entry, 4);
  };
  Add(1, ".text", SHT_PROGBITS, 6, 64, 1);
  Add(2, ".data", SHT_PROGBITS, 3, 68, 4);
  Add(3, ".modinfo", SHT_PROGBITS, 2, 72, 13);
  Add(4, ".gnu.linkonce.this_module", SHT_PROGBITS, 3, 88, 4);
  Add(5, ".symtab", SHT_SYMTAB, 0, 96, 32, 10, 1, 16);
  Add(6, ".rel.data", SHT_REL, SHF_INFO_LINK, 128, 8, 5, 2, 8);
  Add(7, "__versions", SHT_PROGBITS, 2, 144, 64);
  Add(8, "__version_ext_names", SHT_PROGBITS, 2, 208, 5);
  Add(9, "__version_ext_crcs", SHT_PROGBITS, 2, 216, 4);
  Add(10, ".strtab", SHT_STRTAB, 0, 224, Names.size());
  B[64] = '\xc3';
  B.replace(72, 13, "vermagic=6.1\0", 13);
  nativePut(B, 112, Names.find("tick"), 4);
  B[124] = STB_WEAK << 4 | STT_OBJECT;
  nativePut(B, 132, (1u << 8) | R_386_32, 4);
  nativePut(B, 144, 0xdeadbeef, 4);
  B.replace(148, 4, "tick");
  B.replace(208, 4, "tick");
  nativePut(B, 216, 0xdeadbeef, 4);
  B.replace(224, Names.size(), Names.str());
  auto Module = captured(B);
  ASSERT_TRUE(bool(Module)) << llvm::toString(Module.takeError());
  auto Targets = linuxModuleRelocationSections(*Module);
  ASSERT_TRUE(bool(Targets)) << llvm::toString(Targets.takeError());
  ASSERT_EQ(Targets->Targets.size(), 1u);
  ASSERT_EQ(Targets->Targets.lookup(128), 2u);
  EXPECT_EQ(Targets->implicitAddend(128, R_386_32, 0), 0);
  EXPECT_FALSE(Targets->implicitAddend(129, R_386_32, 0));
  EXPECT_FALSE(Targets->implicitAddend(128, R_386_NONE, 0));
  EXPECT_FALSE(Targets->implicitAddend(128, R_386_32, 1));
  EXPECT_FALSE(Targets->implicitAddend(128, R_386_32, UINT64_MAX));
  ASSERT_EQ(Targets->Names.size(), 11u);
  EXPECT_EQ(Targets->Names[1], ".text");
  EXPECT_EQ(Targets->Names[2], ".data");
  EXPECT_EQ(Targets->Names[6], ".rel.data");
  // The table keeps its misleading name ".rel.data" when sh_info changes.
  auto Retarget = [&](unsigned Index) {
    auto Input = B;
    nativePut(Input, 416 + 6 * 40 + 28, Index, 4);
    auto Object = captured(Input);
    ASSERT_TRUE(bool(Object)) << llvm::toString(Object.takeError());
    auto Names = linuxModuleRelocationSections(*Object);
    if (Index == 1) {
      ASSERT_TRUE(bool(Names)) << llvm::toString(Names.takeError());
      EXPECT_EQ(Names->Targets.lookup(128), 1u);
    } else {
      ASSERT_FALSE(bool(Names));
      llvm::consumeError(Names.takeError());
    }
  };
  Retarget(1);
  Retarget(0);
  Retarget(11);
  auto Imports = linuxModuleImports(*Module);
  ASSERT_TRUE(bool(Imports)) << llvm::toString(Imports.takeError());
  ASSERT_EQ(Imports->size(), 1u);
  const auto &Only = Imports->front();
  EXPECT_EQ(Only.Name, "tick");
  EXPECT_EQ(Only.Binding, STB_WEAK);
  EXPECT_EQ(Only.Type, STT_OBJECT);
  EXPECT_EQ(Only.Branches, 0u);
  EXPECT_EQ(Only.Addresses, 1u);
  EXPECT_EQ(Only.Other, 0u);
  // The loader has already relocated the mapped segment. The REL addend
  // still comes from the original word, including at an unaligned site.
  auto Check = [&](unsigned Type, bool Code, uint16_t Prefix, int Addend,
                   LinuxModuleReference Expected, unsigned FunctionSize = 7,
                   bool Overlap = false, unsigned Site = 3) {
    auto Input = B;
    // Add a local function extent for the instruction-boundary check,
    // preserving the original section-relative REL site.
    Input.insert(416, 64, '\0');
    nativePut(Input, 32, 480, 4);
    constexpr unsigned Section = 480 + 2 * 40;
    constexpr unsigned Symbols = 480 + 5 * 40;
    nativePut(Input, Symbols + 16, 416, 4);
    nativePut(Input, Symbols + 20, Overlap ? 64 : 48, 4);
    Input.replace(416, 32, B, 96, 32);
    auto Function = [&](unsigned Base, unsigned Start, unsigned Size) {
      nativePut(Input, Base + 4, Start, 4);
      nativePut(Input, Base + 8, Size, 4);
      Input[Base + 12] = STB_GLOBAL << 4 | STT_FUNC;
      nativePut(Input, Base + 14, 2, 2);
    };
    Function(448, 0, FunctionSize);
    if (Overlap)
      Function(464, 1, 6);
    Input[400] = '\x90';
    nativePut(Input, Section + 8, Code ? 6 : 3, 4);
    nativePut(Input, Section + 16, 400, 4);
    nativePut(Input, Section + 20, 16, 4);
    Input[416 + 16 + 12] = STB_GLOBAL << 4 | STT_NOTYPE;
    nativePut(Input, 128, Site, 4);
    nativePut(Input, 132, (1u << 8) | Type, 4);
    nativePut(Input, 401, Prefix, 2);
    nativePut(Input, 400 + Site, uint32_t(Addend), 4);
    auto Object = captured(Input);
    ASSERT_TRUE(bool(Object)) << llvm::toString(Object.takeError());
    auto Rows = linuxModuleImports(*Object);
    ASSERT_TRUE(bool(Rows)) << llvm::toString(Rows.takeError());
    ASSERT_EQ(Rows->size(), 1u);
    auto Sections = linuxModuleRelocationSections(*Object);
    ASSERT_TRUE(bool(Sections)) << llvm::toString(Sections.takeError());
    EXPECT_EQ(Sections->implicitAddend(128, Type, Site), Addend);
    const auto &R = Rows->front();
    EXPECT_EQ(R.Branches, unsigned(Expected == LinuxModuleReference::Branch));
    EXPECT_EQ(R.Addresses, unsigned(Expected == LinuxModuleReference::Address));
    EXPECT_EQ(R.Other, unsigned(Expected == LinuxModuleReference::Other));
  };
  using Ref = LinuxModuleReference;
  Check(R_386_PC32, true, 0xe890, -4, Ref::Branch);
  Check(R_386_PLT32, true, 0xe990, -4, Ref::Branch);
  Check(R_386_PC32, true, 0x850f, -4, Ref::Branch);
  Check(R_386_PC32, true, 0xe890, 0, Ref::Other);
  Check(R_386_PC32, true, 0x9090, -4, Ref::Other);
  Check(R_386_PC32, false, 0xe890, -4, Ref::Other);
  Check(R_386_PC32, false, 0, 0, Ref::Address);
  Check(R_386_32, false, 0, 4, Ref::Other);
  Check(R_386_32, true, 0xa190, 0, Ref::Other);
  Check(R_386_32, true, 0xb890, 0, Ref::Address); // mov $tick, %eax
  Check(R_386_32, true, 0xbf90, 0, Ref::Address);
  Check(R_386_32, true, 0x6890, 0, Ref::Address); // push $tick
  Check(R_386_32, true, 0x058d, 0, Ref::Address); // lea tick, %eax
  Check(R_386_32, true, 0x00c7, 0, Ref::Address); // movl $tick, (%eax)
  Check(R_386_32, true, 0x42c7, 0, Ref::Address, 8, false, 4);  // disp8
  Check(R_386_32, true, 0x86c7, 0, Ref::Address, 11, false, 7); // disp32
  Check(R_386_32, true, 0x84c7, 0, Ref::Address, 12, false, 8); // SIB + disp32
  Check(R_386_32, true, 0x05c7, 0, Ref::Other, 11);             // movl $0, tick
  Check(R_386_32, true, 0x86c7, 0, Ref::Other, 11); // movl $0, tick(%esi)
  Check(R_386_32, true, 0xf8c7, 0, Ref::Other);     // xbegin
  Check(R_386_32, true, 0x00c7, 1, Ref::Other);
  Check(R_386_32, true, 0x3d90, 0, Ref::Address); // cmp $tick, %eax
  Check(R_386_32, true, 0xfa81, 0, Ref::Address); // cmp $tick, %edx
  Check(R_386_32, true, 0x7b81, 0, Ref::Address, 8, false, 4);
  Check(R_386_32, true, 0xbe81, 0, Ref::Address, 11, false, 7);
  Check(R_386_32, true, 0xbe81, 0, Ref::Other, 11); // cmpl $0, tick(%esi)
  Check(R_386_32, true, 0xc281, 0, Ref::Other);     // add $tick, %edx
  Check(R_386_32, true, 0xfa81, 4, Ref::Other);
  Check(R_386_32, true, 0x058b, 0, Ref::Other); // mov tick, %eax
  Check(R_386_32, true, 0xb88b, 0, Ref::Other); // mov tick(%eax), %edi
  Check(R_386_32, true, 0xb866, 0, Ref::Other); // 16-bit immediate
  Check(R_386_32, true, 0xb890, 1, Ref::Other);
  Check(R_386_32, true, 0xb890, 0, Ref::Other, 0);
  Check(R_386_32, true, 0xb890, 0, Ref::Other, 6);
  Check(R_386_32, true, 0xb890, 0, Ref::Other, 7, true);
  auto Short = B;
  nativePut(Short, 128, 1, 4); // Only three bytes left in .data.
  auto Incomplete = captured(Short);
  ASSERT_TRUE(bool(Incomplete)) << llvm::toString(Incomplete.takeError());
  auto BadField = linuxModuleImports(*Incomplete);
  ASSERT_FALSE(bool(BadField));
  EXPECT_NE(llvm::toString(BadField.takeError()).find("truncated i386"),
            std::string::npos);
  auto Versions = linuxModuleVersions(*Module, 1);
  ASSERT_TRUE(bool(Versions)) << llvm::toString(Versions.takeError());
  ASSERT_EQ(Versions->size(), 1u);
  EXPECT_EQ(Versions->front().first, "tick");
  EXPECT_EQ(Versions->front().second, 0xdeadbeefu);
  auto Limited = linuxModuleVersions(*Module, 0);
  ASSERT_FALSE(bool(Limited));
  llvm::consumeError(Limited.takeError());
  B[216] ^= 1;
  auto Disagree = captured(B);
  ASSERT_TRUE(bool(Disagree)) << llvm::toString(Disagree.takeError());
  auto Conflict = linuxModuleVersions(*Disagree, 1);
  ASSERT_FALSE(bool(Conflict));
  EXPECT_NE(llvm::toString(Conflict.takeError()).find("conflicting"),
            std::string::npos);
}

TEST(LinuxBoot, I386LegacySetupDefaultsToFourSectors) {
  std::string I386(512, 0);
  I386.replace(0, 7, "\177ELF\1\1\1", 7);
  for (const auto &[At, V] :
       {std::pair{16, 2}, {18, 3}, {40, 52}, {42, 32}, {44, 1}, {46, 40}})
    nativePut(I386, At, V, 2);
  for (const auto &[At, V] : {std::pair{20, 1},
                              {24, 0x400100},
                              {28, 52},
                              {52, 1},
                              {60, 0x400000},
                              {64, 0x400000},
                              {68, 512},
                              {72, 512},
                              {76, 5},
                              {80, 4096}})
    nativePut(I386, At, V, 4);
  I386[256] = char(0xc3);
  auto Body = bzImage(I386, false);
  nativePut(Body, 0x206, 0x208, 2);
  auto Loaded = captured(Body);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  EXPECT_EQ(Loaded->Arch, Arch::X86);
  EXPECT_EQ(Loaded->Entry, 0x400100u);
  EXPECT_EQ(identifyImageProfile(*Loaded).System, ImageSystem::Linux);
}

TEST(LinuxBoot, X86PayloadOffsetsAreRelativeToTheSetupEnd) {
  const auto ELF = web::test::nativeELF();
  auto Body = lz4(ELF);
  Body += llvm::fromHex("00020000");
  auto Boot = bzImage(Body);
  auto Loaded = captured(android(1, Boot));
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  EXPECT_EQ(Loaded->Arch, Arch::X64);
  ASSERT_TRUE(Loaded->LinuxContainer);
  EXPECT_EQ(Loaded->LinuxContainer->PayloadOffset, 2048u + 5 * 512 + 32);
  EXPECT_EQ(Loaded->LinuxContainer->X86Protocol, 0x20c);
  EXPECT_EQ(Loaded->LinuxContainer->Compression, "lz4-legacy");
  EXPECT_EQ(llvm::toStringRef(Loaded->Raw), ELF);
  Body.back() = 1;
  refuses(bzImage(Body), "lz4");
  refuses(bzImage(ELF, false), "incompatible kernel architecture");
  refuses(bzImage(web::test::nativeELF(true)),
          "incompatible kernel architecture");
  nativePut(Boot, 0x248, UINT32_MAX, 4);
  refuses(Boot, "invalid protected kernel range");
  Boot = bzImage(ELF);
  nativePut(Boot, 0x1f4, 1, 4);
  refuses(Boot, "invalid protected kernel range");
  Boot = bzImage(ELF);
  nativePut(Boot, 0x206, 0x207, 2);
  refuses(Boot, "unsupported x86 boot protocol");
}

TEST(LinuxBoot, CancellationDuringInflationReturnsNoImage) {
  bool Stop = false;
  BinaryLoadOptions Options;
  Options.Progress.User = Options.Progress.StopUser = &Stop;
  Options.Progress.Callback = [](void *U, const char *Phase, auto, auto,
                                 const char *) {
    if (llvm::StringRef(Phase) == "decompress")
      *static_cast<bool *>(U) = true;
  };
  Options.Progress.Stop = [](void *U) -> int {
    return *static_cast<bool *>(U);
  };
  const auto File = android(4, gzipImage());
  auto Image = loadBinaryBuffer({File, "test"}, Options);
  ASSERT_FALSE(bool(Image));
  EXPECT_EQ(llvm::errorToErrorCode(Image.takeError()),
            std::make_error_code(std::errc::operation_canceled));
  auto Retry = captured(File);
  ASSERT_TRUE(bool(Retry)) << llvm::toString(Retry.takeError());
}

} // namespace
} // namespace neverd
