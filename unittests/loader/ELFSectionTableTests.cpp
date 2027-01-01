//===- ELFSectionTableTests.cpp - The section records of ELF files --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// What the ELF loader asks of the section records of an ordinary ELF file,
/// whatever other files start as one does: a Wii U module is an ELF file of
/// the console's own ABI and type, whose loader has rules of its own.
//===----------------------------------------------------------------------===//

#include "RPXModuleFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/RPX/RPXLoader.h"
#include "neverd/loader/RPX/RPXModule.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/ObjectYAML/yaml2obj.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"

#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

/// An ordinary ELF file: its processor and whether it is linked.
struct Kind {
  const char *Class, *Order, *Machine;
  const char *Code;
  bool IsObject;

  std::string name() const {
    return std::string(Machine) + (IsObject ? " object" : " executable");
  }
};

// `return 42` on each processor.
const Kind kKinds[] = {
    {"ELFCLASS64", "ELFDATA2LSB", "EM_X86_64", "b82a000000c3", false},
    {"ELFCLASS64", "ELFDATA2LSB", "EM_X86_64", "b82a000000c3", true},
    {"ELFCLASS32", "ELFDATA2LSB", "EM_386", "b82a000000c3", false},
    {"ELFCLASS64", "ELFDATA2LSB", "EM_AARCH64", "40058052c0035fd6", false},
    {"ELFCLASS32", "ELFDATA2MSB", "EM_PPC", "3860002a4e800020", false},
    {"ELFCLASS32", "ELFDATA2MSB", "EM_PPC", "3860002a4e800020", true},
};

/// What a test changes of the file.
struct Change {
  /// The fields of the header, behind those every file has.
  std::string Header;
  /// The first section record, before those every file has.
  std::string First;
  /// The fields of the section of constants, behind its address.
  std::string Constants = "AddressAlign: 4";
  std::string Content = "00112233";
};

std::string file(const Kind &K, const Change &C = {}) {
  const std::string Base = K.IsObject ? "" : "Address: 0x401000, ",
                    Data = K.IsObject ? "" : "Address: 0x402000, ";
  std::string YAML =
      llvm::formatv(R"(--- !ELF
FileHeader: {{ Class: {0}, Data: {1}, Type: {2}, Machine: {3}{4}{5} }
Sections:
{6}  - {{ Name: .text, Type: SHT_PROGBITS, Flags: [ SHF_ALLOC, SHF_EXECINSTR ], {7}AddressAlign: 16, Content: "{8}" }
  - {{ Name: .rodata, Type: SHT_PROGBITS, {9}{10}, Content: "{11}" }
)",
                    K.Class, K.Order, K.IsObject ? "ET_REL" : "ET_EXEC",
                    K.Machine, K.IsObject ? "" : ", Entry: 0x401000", C.Header,
                    C.First, Base, K.Code, Data, C.Constants, C.Content)
          .str();
  if (C.Constants.find("Flags") == std::string::npos) {
    const std::string At = "Name: .rodata, Type: SHT_PROGBITS, ";
    YAML.insert(YAML.find(At) + At.size(), "Flags: [ SHF_ALLOC ], ");
  }
  YAML += R"(Symbols:
  - { Name: answer, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text)";
  YAML += K.IsObject ? " }\n" : ", Value: 0x401000 }\n";
  if (!K.IsObject)
    YAML += R"(ProgramHeaders:
  - { Type: PT_LOAD, Flags: [ PF_R, PF_X ], VAddr: 0x401000, FirstSec: .text, LastSec: .text }
  - { Type: PT_LOAD, Flags: [ PF_R ], VAddr: 0x402000, FirstSec: .rodata, LastSec: .rodata }
)";
  llvm::SmallVector<char, 0> Storage;
  std::string Diagnostic;
  auto Obj = llvm::yaml::yaml2ObjectFile(
      Storage, YAML, [&](const llvm::Twine &T) { Diagnostic = T.str(); });
  EXPECT_TRUE(Obj) << Diagnostic << "\n" << YAML;
  return std::string(Storage.begin(), Storage.end());
}

/// A library for x86-64 without section headers. Its code is loaded at address
/// zero, or behind the file's header where \p AfterHeader says so, and the
/// value of the function it exports, `answer`, is zero either way.
std::string withoutSections(bool AfterHeader) {
  const std::string YAML =
      llvm::formatv(R"(--- !ELF
FileHeader: {{ Class: ELFCLASS64, Data: ELFDATA2LSB, Type: ET_DYN, Machine: EM_X86_64, EShOff: 0, EShNum: 0, EShStrNdx: 0 }
Sections:
  - {{ Name: .text, Type: SHT_PROGBITS, Flags: [ SHF_ALLOC, SHF_EXECINSTR ], Address: {0}, Offset: 0x1000, Content: "{2}" }
  - {{ Name: .hash, Type: SHT_HASH, Flags: [ SHF_ALLOC ], Address: 0x2000, Offset: 0x2000, Bucket: [ 1 ], Chain: [ 0, 0 ] }
  - {{ Name: .dynsym, Type: SHT_DYNSYM, Flags: [ SHF_ALLOC ], Address: 0x2100, Offset: 0x2100 }
  - {{ Name: .dynstr, Type: SHT_STRTAB, Flags: [ SHF_ALLOC ], Address: 0x2200, Offset: 0x2200 }
  - Name: .dynamic
    Type: SHT_DYNAMIC
    Flags: [ SHF_ALLOC ]
    Address: 0x2300
    Offset: 0x2300
    Entries:
      - {{ Tag: DT_HASH, Value: 0x2000 }
      - {{ Tag: DT_SYMTAB, Value: 0x2100 }
      - {{ Tag: DT_SYMENT, Value: 24 }
      - {{ Tag: DT_STRTAB, Value: 0x2200 }
      - {{ Tag: DT_STRSZ, Value: 8 }
      - {{ Tag: DT_NULL, Value: 0 }
DynamicSymbols:
  - {{ Name: answer, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0, Size: 6 }
ProgramHeaders:
  - {{ Type: PT_LOAD, Flags: [ PF_R, PF_X ], VAddr: 0, Offset: {1}, LastSec: .text, FirstSec: .text }
  - {{ Type: PT_LOAD, Flags: [ PF_R ], VAddr: 0x2000, FirstSec: .hash, LastSec: .dynamic }
  - {{ Type: PT_DYNAMIC, Flags: [ PF_R ], VAddr: 0x2300, FirstSec: .dynamic, LastSec: .dynamic }
)",
                    AfterHeader ? "0x1000" : "0", AfterHeader ? "0" : "0x1000",
                    kKinds[0].Code)
          .str();
  llvm::SmallVector<char, 0> Storage;
  std::string Diagnostic;
  auto Obj = llvm::yaml::yaml2ObjectFile(
      Storage, YAML, [&](const llvm::Twine &T) { Diagnostic = T.str(); });
  EXPECT_TRUE(Obj) << Diagnostic << "\n" << YAML;
  return std::string(Storage.begin(), Storage.end());
}

/// A file of \p Bytes for as long as this lives.
class OnDisk {
public:
  explicit OnDisk(llvm::StringRef Bytes) {
    EXPECT_FALSE(llvm::sys::fs::createTemporaryFile("table", "elf", Path));
    std::ofstream Out(path(), std::ios::binary);
    Out.write(Bytes.data(), Bytes.size());
  }
  ~OnDisk() { llvm::sys::fs::remove(Path); }
  OnDisk(const OnDisk &) = delete;
  OnDisk &operator=(const OnDisk &) = delete;

  std::string path() const { return Path.str().str(); }

private:
  llvm::SmallString<128> Path;
};

/// Load \p Bytes by the loader the file's own header picks, which is to be
/// \p LoaderType.
template <typename LoaderType>
llvm::Expected<BinaryImage> loadAs(llvm::StringRef Bytes) {
  const OnDisk File(Bytes);
  const std::unique_ptr<Loader> Picked = Loader::create(File.path());
  if (!Picked)
    return llvm::createStringError("no loader");
  EXPECT_NE(dynamic_cast<LoaderType *>(Picked.get()), nullptr);
  return Picked->load(File.path());
}

std::string failureOf(llvm::Expected<BinaryImage> Img) {
  if (Img)
    return {};
  return llvm::toString(Img.takeError());
}

const Section *named(const BinaryImage &Img, llvm::StringRef Name) {
  const auto At = llvm::find_if(
      Img.Sections, [&](const Section &S) { return S.Name == Name; });
  return At == Img.Sections.end() ? nullptr : &*At;
}

/// The bytes in memory of the section \p Name.
std::string bytesOf(const BinaryImage &Img, llvm::StringRef Name) {
  const Section *S = named(Img, Name);
  const uint8_t *Mapped = S ? Img.readVA(S->VA, S->Size) : nullptr;
  return Mapped ? llvm::toHex(llvm::ArrayRef(Mapped, S->Size)) : "none";
}

TEST(ELFSectionTable, AnOrdinaryFileGoesToTheELFLoader) {
  for (const Kind &K : kKinds) {
    SCOPED_TRACE(K.name());
    const std::string Bytes = file(K);
    EXPECT_FALSE(rpx::hasRPXHeader(llvm::arrayRefFromStringRef(Bytes)));
    llvm::Expected<BinaryImage> Img = loadAs<ELFLoader>(Bytes);
    ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
    const Section *Constants = named(*Img, ".rodata");
    ASSERT_NE(Constants, nullptr);
    EXPECT_EQ(Constants->Alignment, 4u);
    EXPECT_EQ(bytesOf(*Img, ".rodata"), "00112233");
    EXPECT_EQ(bytesOf(*Img, ".text"), llvm::StringRef(K.Code).upper());
    const OnDisk File(Bytes);
    for (const LoadCandidate &Row : identifyFile(File.path()))
      EXPECT_NE(Row.Row, LoadRow::RPX);
  }
}

TEST(ELFSectionTable, RefusesAnAlignmentThatIsNoPowerOfTwo) {
  for (const Kind &K : kKinds) {
    SCOPED_TRACE(K.name());
    for (const char *Alignment : {"3", "12", "24", "0x8000001"}) {
      Change C;
      C.Constants = std::string("AddressAlign: ") + Alignment;
      EXPECT_NE(
          failureOf(loadAs<ELFLoader>(file(K, C))).find("section alignment"),
          std::string::npos)
          << Alignment;
    }
  }
}

TEST(ELFSectionTable, ReadsTheIndexOfTheNamesFromTheFirstRecord) {
  // More sections than the header's field can count leave the index of the
  // section of names in the first section record.
  for (const Kind &K : kKinds) {
    SCOPED_TRACE(K.name());
    Change C;
    C.Header = ", EShStrNdx: 0xFFFF";
    C.First = "  - { Type: SHT_NULL, Link: .shstrtab }\n";
    llvm::Expected<BinaryImage> Img = loadAs<ELFLoader>(file(K, C));
    ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
    EXPECT_EQ(bytesOf(*Img, ".text"), llvm::StringRef(K.Code).upper());
    EXPECT_EQ(bytesOf(*Img, ".rodata"), "00112233");
  }
}

TEST(ELFSectionTable, InvalidNameIndicesNeedAnIndependentMapForAnalysis) {
  for (const Kind &K : kKinds) {
    SCOPED_TRACE(K.name());
    for (const char *Index : {"99", "0xFFFF"}) {
      SCOPED_TRACE(Index);
      Change C;
      C.Header = std::string(", EShStrNdx: ") + Index;
      // The first record names a section the file does not have either.
      C.First = "  - { Type: SHT_NULL, Link: 99 }\n";
      const std::string Bytes = file(K, C);
      const llvm::MemoryBufferRef Buffer(Bytes, "index");
      EXPECT_FALSE(llvm::toString(ELFLoader().validateBuffer(Buffer)).empty());
      auto Img = loadAs<ELFLoader>(Bytes);
      if (K.IsObject) {
        EXPECT_FALSE(failureOf(std::move(Img)).empty());
        continue;
      }
      ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
      EXPECT_TRUE(Img->Sections.empty());
      ASSERT_EQ(Img->LoadDiagnostics.size(), 1u);
      EXPECT_EQ(Img->LoadDiagnostics.front().Code, "elf.section_table_invalid");
      const size_t Size = llvm::StringRef(K.Code).size() / 2;
      const auto *Code = Img->readVA(0x401000, Size);
      ASSERT_NE(Code, nullptr);
      EXPECT_EQ(llvm::toHex(llvm::ArrayRef(Code, Size)),
                llvm::StringRef(K.Code).upper());
    }
  }
}

TEST(ELFSectionTable, TakesNoSectionForACompressedOne) {
  // The flag by which a Wii U module marks a zlib stream belongs to the
  // operating system in ELF: elsewhere it says nothing of the bytes.
  const std::string Stream = llvm::toHex(
      rpx_test::compressed({'c', 'o', 'n', 's', 't', 'a', 'n', 't', 's'}));
  for (const Kind &K : kKinds) {
    SCOPED_TRACE(K.name());
    Change C;
    C.Constants = "ShFlags: 0x8000002, AddressAlign: 4";
    C.Content = Stream;
    llvm::Expected<BinaryImage> Img = loadAs<ELFLoader>(file(K, C));
    ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
    EXPECT_EQ(bytesOf(*Img, ".rodata"), Stream);
  }
}

// Zero is the address of a function where the code of a segment starts there,
// and names nothing where the header of the file does.
TEST(ELFSectionTable, AFunctionAtAddressZeroNeedsNoSectionHeaders) {
  const auto IsAnswer = [](const auto &Named) {
    return Named.Name == "answer";
  };
  llvm::Expected<BinaryImage> Img =
      loadAs<ELFLoader>(withoutSections(/*AfterHeader=*/false));
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_TRUE(Img->Sections.empty());
  const auto Function = llvm::find_if(Img->Symbols, IsAnswer);
  ASSERT_NE(Function, Img->Symbols.end());
  EXPECT_TRUE(Function->IsFunc);
  EXPECT_EQ(Function->Addr, 0u);
  EXPECT_EQ(Function->Size, 6u);
  ASSERT_EQ(Img->Exports.size(), 1u);
  EXPECT_EQ(Img->Exports[0].Name, "answer");
  EXPECT_EQ(Img->Exports[0].Addr, 0u);

  llvm::Expected<BinaryImage> Behind =
      loadAs<ELFLoader>(withoutSections(/*AfterHeader=*/true));
  ASSERT_TRUE(static_cast<bool>(Behind)) << llvm::toString(Behind.takeError());
  EXPECT_FALSE(llvm::any_of(Behind->Symbols, IsAnswer));
  EXPECT_FALSE(llvm::any_of(Behind->Exports, IsAnswer));
}

TEST(ELFSectionTable, OnlyTheConsolesTypeUnderItsABIIsAModule) {
  using namespace llvm::ELF;
  constexpr size_t kABIAt = EI_OSABI, kTypeAt = EI_NIDENT;
  const Kind &PowerPC = kKinds[4];
  const auto With = [&](uint8_t ABI, uint16_t Type) {
    std::string Bytes = file(PowerPC);
    Bytes[kABIAt] = static_cast<char>(ABI);
    Bytes[kTypeAt] = static_cast<char>(Type >> 8);
    Bytes[kTypeAt + 1] = static_cast<char>(Type);
    return Bytes;
  };
  // Either alone is an ELF file the ELF loader refuses, by its own word.
  EXPECT_NE(failureOf(loadAs<ELFLoader>(With(0xCA, ET_EXEC)))
                .find("unsupported integer ELF platform ABI"),
            std::string::npos);
  EXPECT_NE(failureOf(loadAs<ELFLoader>(With(ELFOSABI_NONE, 0xFE01)))
                .find("unsupported integer ELF image type"),
            std::string::npos);
  EXPECT_NE(failureOf(loadAs<ELFLoader>(With(ELFOSABI_LINUX, 0xFE01)))
                .find("unsupported integer ELF image type"),
            std::string::npos);
  // The same bytes under both are a module, one that says nothing of how to
  // load it.
  const std::string Both = With(0xCA, 0xFE01);
  EXPECT_TRUE(rpx::hasRPXHeader(llvm::arrayRefFromStringRef(Both)));
  EXPECT_NE(failureOf(loadAs<RPXLoader>(Both)).find("Wii U module: "),
            std::string::npos);
  // Another processor, class or byte order makes no module of them.
  for (const Kind &K : kKinds) {
    std::string Bytes = file(K);
    Bytes[kABIAt] = static_cast<char>(0xCA);
    const bool IsBig = llvm::StringRef(K.Order) == "ELFDATA2MSB";
    Bytes[kTypeAt + (IsBig ? 0 : 1)] = static_cast<char>(0xFE);
    Bytes[kTypeAt + (IsBig ? 1 : 0)] = 1;
    EXPECT_EQ(rpx::hasRPXHeader(llvm::arrayRefFromStringRef(Bytes)),
              llvm::StringRef(K.Machine) == "EM_PPC")
        << K.name();
  }
}

} // namespace
