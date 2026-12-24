//===- StaticLibraryTests.cpp - Members of static libraries ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Static libraries the tests write with LLVM's archive writer: the rows
/// identify gives each member, the member a load reads by its name, id or
/// position, the only object a load reads unasked, and the members that
/// hold no code: import records, thin members and plain files.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/Archive/StaticLibrary.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/ArchiveWriter.h"
#include "llvm/Object/COFFImportFile.h"
#include "llvm/ObjectYAML/yaml2obj.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SHA256.h"

#include <algorithm>
#include <fstream>
#include <string>
#include <vector>

using namespace neverd;

namespace {

/// An x86-64 relocatable object whose text holds \p Function: `mov eax,
/// Value; ret`.
std::string object(llvm::StringRef Function, unsigned Value) {
  const std::string Text =
      llvm::formatv("b8{0:x-2}{1:x-2}0000c3", Value & 0xff, Value >> 8 & 0xff)
          .str();
  const std::string YAML = llvm::formatv(R"(--- !ELF
FileHeader: {{ Class: ELFCLASS64, Data: ELFDATA2LSB, Type: ET_REL, Machine: EM_X86_64 }
Sections:
  - {{ Name: .text, Type: SHT_PROGBITS, Flags: [ SHF_ALLOC, SHF_EXECINSTR ], AddressAlign: 16, Content: "{0}" }
Symbols:
  - {{ Name: {1}, Type: STT_FUNC, Binding: STB_GLOBAL, Section: .text, Value: 0, Size: 6 }
)",
                                         Text, Function)
                               .str();
  llvm::SmallVector<char, 0> Storage;
  std::string Diagnostic;
  auto Obj = llvm::yaml::yaml2ObjectFile(
      Storage, YAML, [&](const llvm::Twine &T) { Diagnostic = T.str(); });
  EXPECT_TRUE(Obj) << Diagnostic;
  return std::string(Storage.begin(), Storage.end());
}

struct Entry {
  std::string Name;
  std::string Bytes;
};

/// An archive of \p Entries in the layout \p Kind, with a symbol table.
std::string library(
    const std::vector<Entry> &Entries, bool Thin = false,
    llvm::object::Archive::Kind Kind = llvm::object::Archive::K_GNU,
    llvm::SymtabWritingMode Symbols = llvm::SymtabWritingMode::NormalSymtab) {
  std::vector<llvm::NewArchiveMember> Members;
  for (const Entry &E : Entries) {
    llvm::NewArchiveMember Member;
    Member.Buf = llvm::MemoryBuffer::getMemBufferCopy(E.Bytes, E.Name);
    Member.MemberName = E.Name;
    Members.push_back(std::move(Member));
  }
  auto Buffer = llvm::writeArchiveToBuffer(Members, Symbols, Kind,
                                           /*Deterministic=*/true, Thin);
  EXPECT_TRUE(bool(Buffer)) << llvm::toString(Buffer.takeError());
  return Buffer ? (*Buffer)->getBuffer().str() : std::string();
}

class StaticLibrary : public ::testing::Test {
protected:
  void TearDown() override {
    for (const std::string &Path : Paths)
      llvm::sys::fs::remove(Path);
  }

  std::string write(const std::string &Bytes) {
    llvm::SmallString<128> Path;
    EXPECT_FALSE(
        llvm::sys::fs::createTemporaryFile("neverd-library", "a", Path));
    std::ofstream(Path.str().str(), std::ios::binary) << Bytes;
    Paths.push_back(Path.str().str());
    return Paths.back();
  }

  static llvm::Expected<BinaryImage> load(const std::string &Path,
                                          archive::MemberChoice Member = {}) {
    BinaryLoadOptions Options;
    Options.Choice.ArchiveMember = std::move(Member);
    return loadBinary(Path, Options);
  }

  static bool names(const BinaryImage &Image, llvm::StringRef Function) {
    return std::any_of(Image.Symbols.begin(), Image.Symbols.end(),
                       [&](const Symbol &S) { return S.Name == Function; });
  }

  std::vector<std::string> Paths;
};

TEST_F(StaticLibrary, EachMemberIsARowOfItsOwn) {
  const std::string Path = write(library({{"alpha.o", object("alpha", 1)},
                                          {"beta.o", object("beta", 2)},
                                          {"notes.txt", "not an object\n"}}));
  const std::vector<LoadCandidate> Rows = identifyFile(Path);
  ASSERT_EQ(Rows.size(), 4u);
  for (unsigned K = 0; K < 2; ++K) {
    SCOPED_TRACE(K);
    EXPECT_EQ(Rows[K].Row, LoadRow::ArchiveMember);
    EXPECT_TRUE(Rows[K].Loadable) << Rows[K].Reason;
    EXPECT_EQ(Rows[K].TheArch, Arch::X64);
    EXPECT_EQ(Rows[K].Format, BinaryFormat::ELF);
  }
  EXPECT_EQ(Rows[0].ArchiveMember, "alpha.o");
  EXPECT_EQ(Rows[1].ArchiveMember, "beta.o");
  EXPECT_EQ(llvm::StringRef(Rows[0].Description)
                .starts_with("Member alpha.o of a static library: ELF64"),
            true)
      << Rows[0].Description;
  // A plain file is listed, as no object file.
  EXPECT_EQ(Rows[2].ArchiveMember, "notes.txt");
  EXPECT_FALSE(Rows[2].Loadable);
  EXPECT_EQ(Rows[2].Description,
            "Member notes.txt of a static library: no object file");
  EXPECT_EQ(Rows[3].Row, LoadRow::Binary);
}

TEST_F(StaticLibrary, ALoadReadsTheMemberItNames) {
  const std::string Alpha = object("alpha", 1), Beta = object("beta", 2);
  const std::string Bytes =
      library({{"alpha.o", Alpha}, {"beta.o", Beta}, {"notes.txt", "x\n"}});
  const std::string Path = write(Bytes);
  // By its name.
  auto Image = load(Path, {"beta.o", {}});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Format, BinaryFormat::ELF);
  EXPECT_EQ(Image->Arch, Arch::X64);
  EXPECT_TRUE(names(*Image, "beta"));
  EXPECT_FALSE(names(*Image, "alpha"));
  EXPECT_EQ(Image->ArchiveMember, "beta.o");
  // The image's input is the library: its digest is the library's, and its
  // member's bytes lie where the image says.
  EXPECT_EQ(*Image->InputFileSHA256,
            llvm::SHA256::hash(llvm::arrayRefFromStringRef(Bytes)));
  EXPECT_EQ(Bytes.substr(Image->ArchiveMemberOffset, Beta.size()), Beta);
  // By its position, and by its id.
  Image = load(Path, {{}, 0});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(names(*Image, "alpha"));
  EXPECT_EQ(Image->ArchiveMember, "alpha.o");
  auto Library =
      llvm::object::Archive::create(llvm::MemoryBufferRef(Bytes, "library"));
  ASSERT_TRUE(bool(Library)) << llvm::toString(Library.takeError());
  auto Members = archive::listMembers(**Library);
  ASSERT_TRUE(bool(Members)) << llvm::toString(Members.takeError());
  ASSERT_EQ(Members->size(), 3u);
  Image = load(Path, {archive::memberID((*Members)[1].HeaderOffset), {}});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(names(*Image, "beta"));
  // A member that is no object file, a name no member has and a position
  // past the last are refused.
  for (const archive::MemberChoice &Choice :
       {archive::MemberChoice{"notes.txt", {}},
        archive::MemberChoice{"gamma.o", {}}, archive::MemberChoice{{}, 3}}) {
    Image = load(Path, Choice);
    ASSERT_FALSE(bool(Image));
    llvm::consumeError(Image.takeError());
  }
  // With more than one object, a load that names none reads none.
  Image = load(Path);
  ASSERT_FALSE(bool(Image));
  EXPECT_EQ(llvm::toString(Image.takeError()),
            "static library: the static library holds 2 object files "
            "(alpha.o, beta.o): choose one by its name, id or position with "
            "archive_member");
}

TEST_F(StaticLibrary, EveryLayoutOfTheFormatReads) {
  // The GNU, BSD, Darwin and Windows layouts spell long names, the symbol
  // table and the members' alignment apart.
  const std::string LongName = "a_member_with_a_long_name.o";
  for (const auto Kind :
       {llvm::object::Archive::K_GNU, llvm::object::Archive::K_BSD,
        llvm::object::Archive::K_DARWIN, llvm::object::Archive::K_COFF}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    const std::string Path = write(library(
        {{"alpha.o", object("alpha", 1)}, {LongName, object("beta", 2)}},
        /*Thin=*/false, Kind, llvm::SymtabWritingMode::NoSymtab));
    const std::vector<LoadCandidate> Rows = identifyFile(Path);
    ASSERT_EQ(Rows.size(), 3u);
    EXPECT_EQ(Rows[0].ArchiveMember, "alpha.o");
    EXPECT_EQ(Rows[1].ArchiveMember, LongName);
    EXPECT_TRUE(Rows[0].Loadable && Rows[1].Loadable);
    auto Image = load(Path, {LongName, {}});
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    EXPECT_TRUE(names(*Image, "beta"));
  }
}

TEST_F(StaticLibrary, TheOnlyObjectIsReadUnasked) {
  const std::string Path =
      write(library({{"notes.txt", "x\n"}, {"alpha.o", object("alpha", 1)}}));
  auto Image = load(Path);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(names(*Image, "alpha"));
  EXPECT_EQ(Image->ArchiveMember, "alpha.o");
  // A member chosen for a file that is no library refuses the load.
  const std::string Object = write(object("alpha", 1));
  auto Plain = load(Object, {"alpha.o", {}});
  ASSERT_FALSE(bool(Plain));
  EXPECT_EQ(llvm::toString(Plain.takeError()),
            "a member is chosen, but the file is no static library or "
            "Mach-O file set");
}

TEST_F(StaticLibrary, MembersThatShareANameAreToldApartByTheirIds) {
  const std::string Path = write(library(
      {{"same.o", object("first", 1)}, {"same.o", object("second", 2)}}));
  const std::vector<LoadCandidate> Rows = identifyFile(Path);
  ASSERT_EQ(Rows.size(), 3u);
  ASSERT_TRUE(
      llvm::StringRef(Rows[0].ArchiveMember).starts_with("ar.member.0x"))
      << Rows[0].ArchiveMember;
  ASSERT_NE(Rows[0].ArchiveMember, Rows[1].ArchiveMember);
  EXPECT_EQ(llvm::StringRef(Rows[1].Description)
                .starts_with("Member same.o (" + Rows[1].ArchiveMember +
                             ") of a static library: ELF64"),
            true)
      << Rows[1].Description;
  auto Image = load(Path, {"same.o", {}});
  ASSERT_FALSE(bool(Image));
  EXPECT_EQ(llvm::toString(Image.takeError()),
            "static library: Ambiguous archive member name. Select its id or "
            "index");
  Image = load(Path, {Rows[1].ArchiveMember, {}});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(names(*Image, "second"));
  EXPECT_EQ(Image->ArchiveMember, Rows[1].ArchiveMember);
}

TEST_F(StaticLibrary, TheSymbolTableNamesTheMemberThatDefinesAFunction) {
  // Two members define first, as a linker meets them in turn; a name with an
  // underscore before it, as Mach-O spells a C function's, is found without.
  const std::string Bytes = library({{"alpha.o", object("alpha", 1)},
                                     {"first.o", object("first", 2)},
                                     {"again.o", object("first", 3)},
                                     {"darwin.o", object("_gamma", 4)}});
  auto Library =
      llvm::object::Archive::create(llvm::MemoryBufferRef(Bytes, "library"));
  ASSERT_TRUE(bool(Library)) << llvm::toString(Library.takeError());
  auto Members = archive::listMembers(**Library);
  ASSERT_TRUE(bool(Members)) << llvm::toString(Members.takeError());
  const auto Defining = [&](llvm::StringRef Symbol) -> std::string {
    auto Found = archive::memberDefining(**Library, *Members, Symbol);
    if (!Found) {
      ADD_FAILURE() << llvm::toString(Found.takeError());
      return {};
    }
    return *Found ? (*Found)->Key : std::string("none");
  };
  EXPECT_EQ(Defining("alpha"), "alpha.o");
  EXPECT_EQ(Defining("first"), "first.o");
  EXPECT_EQ(Defining("gamma"), "darwin.o");
  EXPECT_EQ(Defining("delta"), "none");
}

TEST_F(StaticLibrary, ImportRecordsAndThinMembersHoldNoCode) {
  // An import library: one row for the DLL its records name.
  llvm::SmallString<128> ImportPath;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-imports", "lib", ImportPath));
  Paths.push_back(ImportPath.str().str());
  std::vector<llvm::object::COFFShortExport> Exports(3);
  Exports[0].Name = "CreateFileW";
  Exports[1].Name = "ReadFile";
  Exports[2].Name = "CloseHandle";
  ASSERT_FALSE(bool(llvm::object::writeImportLibrary(
      "KERNEL32.dll", ImportPath, Exports, llvm::COFF::IMAGE_FILE_MACHINE_AMD64,
      /*MinGW=*/false)));
  std::vector<LoadCandidate> Rows = identifyFile(ImportPath.str().str());
  const auto Imports =
      std::find_if(Rows.begin(), Rows.end(), [](const LoadCandidate &Row) {
        return Row.Row == LoadRow::ImportLibrary;
      });
  ASSERT_NE(Imports, Rows.end());
  EXPECT_EQ(Imports->Description, "Import library of KERNEL32.dll: 3 imports");
  EXPECT_FALSE(Imports->Loadable);
  // A thin archive's members are files of their own.
  const std::string Thin =
      write(library({{"alpha.o", object("alpha", 1)}}, /*Thin=*/true));
  Rows = identifyFile(Thin);
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(Rows[0].ArchiveMember, "alpha.o");
  EXPECT_FALSE(Rows[0].Loadable);
  EXPECT_EQ(Rows[0].Reason, "the member alpha.o of a thin archive lives in a "
                            "file of its own: load that file");
  auto Image = load(Thin, {"alpha.o", {}});
  ASSERT_FALSE(bool(Image));
  llvm::consumeError(Image.takeError());
}

} // namespace
