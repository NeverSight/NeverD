//===- RPXModuleTests.cpp - Reading Wii U modules -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading Wii U modules the tests lay out: what a module says, modules that
/// are damaged or whose parts do not fit together, where the loader puts the
/// sections and what they import, which words it relocates and which it
/// leaves, and how identify, a load and the fast route read one.
//===----------------------------------------------------------------------===//

#include "RPXModuleFixture.h"
#include "gtest/gtest.h"

#include "neverd/fast/FastDecompile.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/Loader.h"
#include "neverd/loader/RPX/RPXLoader.h"
#include "neverd/loader/RPX/RPXModule.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>
#include <zlib.h>

using namespace neverd;
using namespace neverd::rpx_test;

namespace {

/// Where the file has its section records, and how long each is.
constexpr size_t kTable = 0x40, kRecord = 40;

/// Where the file has the field \p Field of the record of \p Section, both
/// counted from zero.
constexpr size_t recordAt(unsigned Section, unsigned Field) {
  return kTable + Section * kRecord + Field * 4;
}

std::string failureOf(const Bytes &File) {
  llvm::Expected<rpx::Module> M = rpx::readRPX(File);
  if (M)
    return {};
  return llvm::toString(M.takeError());
}

/// Why the module that \p Change makes of the test's does not read.
std::string failureWith(const std::function<void(TestModule &)> &Change) {
  TestModule M = program();
  Change(M);
  return failureOf(M.file());
}

std::unique_ptr<llvm::MemoryBuffer> buffer(const Bytes &File) {
  return llvm::MemoryBuffer::getMemBuffer(
      llvm::StringRef(reinterpret_cast<const char *>(File.data()), File.size()),
      "app.rpx", /*RequiresNullTerminator=*/false);
}

llvm::Expected<BinaryImage> load(const TestModule &M) {
  RPXLoader L;
  return L.loadBuffer(buffer(M.file())->getMemBufferRef());
}

std::string loadFailureOf(const TestModule &M) {
  llvm::Expected<BinaryImage> Img = load(M);
  if (Img)
    return {};
  return llvm::toString(Img.takeError());
}

/// The big-endian word the image holds at \p Address.
uint32_t wordAt(const BinaryImage &Img, va_t Address) {
  const uint8_t *Data = Img.readVA(Address, 4);
  return Data ? llvm::support::endian::read32be(Data) : 0;
}

va_t importAt(const BinaryImage &Img, llvm::StringRef Name) {
  const auto At = llvm::find_if(
      Img.Imports, [&](const Import &I) { return I.Name == Name; });
  return At == Img.Imports.end() ? 0 : At->IATAddr;
}

const Section *named(const BinaryImage &Img, llvm::StringRef Name) {
  const auto At = llvm::find_if(
      Img.Sections, [&](const Section &S) { return S.Name == Name; });
  return At == Img.Sections.end() ? nullptr : &*At;
}

bool saysOf(const BinaryImage &Img, llvm::StringRef Code,
            llvm::StringRef Text) {
  return llvm::any_of(Img.LoadDiagnostics, [&](const auto &D) {
    return D.Code == Code && llvm::StringRef(D.Message).contains(Text);
  });
}

/// The branch at \p Address, which goes to \p Target.
uint32_t branch(va_t Address, va_t Target, bool Links) {
  return 0x48000000u | (static_cast<uint32_t>(Target - Address) & 0x03FFFFFC) |
         (Links ? 1 : 0);
}

/// The fast route's text of every function of \p Img.
std::string fastText(const BinaryImage &Img) {
  std::vector<std::pair<va_t, std::string>> Functions;
  for (const Symbol &S : Img.Symbols)
    if (S.IsFunc)
      Functions.emplace_back(S.Addr, S.Name);
  llvm::sort(Functions);
  std::string Output;
  llvm::raw_string_ostream OS(Output);
  llvm::Error Failure = fast::fastDecompile(Img, Functions, OS);
  EXPECT_FALSE(static_cast<bool>(Failure))
      << llvm::toString(std::move(Failure));
  return Output;
}

/// \p Data as the tools for modules write it: its size, then the stream zlib
/// makes of it.
Bytes deflated(const Bytes &Data, int Level = Z_BEST_COMPRESSION) {
  uLongf Written = compressBound(static_cast<uLong>(Data.size()));
  Bytes Stream(Written);
  EXPECT_EQ(compress2(Stream.data(), &Written, Data.data(),
                      static_cast<uLong>(Data.size()), Level),
            Z_OK);
  Stream.resize(Written);
  Bytes Out;
  add32(Out, static_cast<uint32_t>(Data.size()));
  Out.insert(Out.end(), Stream.begin(), Stream.end());
  return Out;
}

/// Constants that deflate to much less: a line many times over, then one
/// text no other place has.
constexpr llvm::StringLiteral kLastText = "The last text of the constants";
Bytes longConstants() {
  Bytes B;
  while (B.size() < 0x20000)
    addText(B, "a line of the constants");
  addText(B, kLastText.str());
  return B;
}

//===----------------------------------------------------------------------===//
// Reading
//===----------------------------------------------------------------------===//

TEST(RPXModule, ReadsWhatTheModuleSays) {
  const Bytes File = program().file();
  ASSERT_TRUE(rpx::hasRPXHeader(File));
  llvm::Expected<rpx::Module> M = rpx::readRPX(File);
  ASSERT_TRUE(static_cast<bool>(M)) << llvm::toString(M.takeError());
  EXPECT_EQ(M->Entry, kText);
  EXPECT_TRUE(M->Info.IsProgram);
  EXPECT_EQ(M->Info.TextSize, 0x60u);
  EXPECT_EQ(M->Info.StackSize, 0x10000u);
  EXPECT_EQ(M->Info.HeapSize, 0x8000u);
  EXPECT_EQ(M->Info.MinimumSDK, 0x5078u);
  EXPECT_EQ(M->Info.SDKVersion, 0x51BAu);
  EXPECT_TRUE(M->Remarks.empty());

  ASSERT_EQ(M->Sections.size(), size_t(SectionCount));
  // The file holds the code as a zlib stream, longer than the code here.
  const rpx::Section &Code = M->Sections[Text];
  EXPECT_EQ(Code.Name, ".text");
  EXPECT_EQ(Code.Address, kText);
  EXPECT_EQ(Code.Size, 0x5Cu);
  EXPECT_EQ(Code.FileSize, 0x5Cu + 15);
  EXPECT_EQ(Code.Data, program().Sections[Text].Data);
  EXPECT_EQ(M->Sections[Zeros].Size, 0x40u);
  EXPECT_TRUE(M->Sections[Zeros].Data.empty());
  for (const rpx::Section &S : M->Sections)
    EXPECT_TRUE(S.Intact) << S.Name;

  ASSERT_EQ(M->Imports.size(), 3u);
  EXPECT_EQ(M->Imports[0].Library, "coreinit");
  EXPECT_EQ(M->Imports[0].Name, "report");
  EXPECT_EQ(M->Imports[0].Symbol, uint32_t(Report));
  EXPECT_EQ(M->Imports[0].Address, kFunctionImports + 0x18);
  EXPECT_TRUE(M->Imports[0].IsFunction);
  EXPECT_EQ(M->Imports[1].Name, "finish");
  EXPECT_EQ(M->Imports[2].Library, "gx2");
  EXPECT_EQ(M->Imports[2].Name, "counter");
  EXPECT_FALSE(M->Imports[2].IsFunction);
  EXPECT_FALSE(M->Imports[2].IsThreadLocal);

  ASSERT_EQ(M->Exports.size(), 3u);
  EXPECT_EQ(M->Exports[0].Name, "twice");
  EXPECT_EQ(M->Exports[0].Address, kTwice);
  EXPECT_TRUE(M->Exports[0].IsFunction);
  EXPECT_EQ(M->Exports[1].Name, "table");
  EXPECT_FALSE(M->Exports[1].IsFunction);
  EXPECT_FALSE(M->Exports[1].IsThreadLocal);
  EXPECT_EQ(M->Exports[2].Name, "slot");
  EXPECT_EQ(M->Exports[2].Address, 8u);
  EXPECT_TRUE(M->Exports[2].IsThreadLocal);

  ASSERT_EQ(M->Relocations.size(), 13u);
  EXPECT_EQ(M->Relocations[1].Address, kText + 0x10);
  EXPECT_EQ(M->Relocations[1].Addend, 0x38);
  EXPECT_EQ(M->Relocations[12].Section, Data);
}

TEST(RPXModule, KnowsAModuleByItsHeaderAlone) {
  using namespace llvm::ELF;
  const Bytes Whole = program().file();
  EXPECT_FALSE(rpx::hasRPXHeader({}));
  EXPECT_FALSE(rpx::hasRPXHeader(Bytes{0x7F, 'E', 'L', 'F'}));
  EXPECT_FALSE(rpx::hasRPXHeader(llvm::ArrayRef(Whole).take_front(51)));
  EXPECT_TRUE(rpx::hasRPXHeader(llvm::ArrayRef(Whole).take_front(52)));
  const auto With = [&](size_t At, uint8_t Value) {
    Bytes File = Whole;
    File[At] = Value;
    return rpx::hasRPXHeader(File);
  };
  EXPECT_FALSE(With(0, 0));
  EXPECT_FALSE(With(EI_CLASS, ELFCLASS64));
  EXPECT_FALSE(With(EI_DATA, ELFDATA2LSB));
  for (const unsigned ABI : std::vector<unsigned>{
           ELFOSABI_NONE, ELFOSABI_LINUX, ELFOSABI_STANDALONE, 0xC9, 0xCB})
    EXPECT_FALSE(With(EI_OSABI, static_cast<uint8_t>(ABI))) << ABI;
  EXPECT_FALSE(With(0x13, EM_PPC64)) << "another machine";
  // The type is one of those the operating system defines. The console does
  // not ask which.
  const auto OfType = [&](uint16_t Type) {
    Bytes File = Whole;
    File[0x10] = static_cast<uint8_t>(Type >> 8);
    File[0x11] = static_cast<uint8_t>(Type);
    return rpx::hasRPXHeader(File);
  };
  for (const unsigned Type :
       std::vector<unsigned>{ET_NONE, ET_REL, ET_EXEC, ET_DYN, ET_CORE,
                             ET_LOOS - 1, ET_HIOS + 1, ET_HIPROC})
    EXPECT_FALSE(OfType(static_cast<uint16_t>(Type))) << Type;
  EXPECT_TRUE(OfType(0xFE01));
  EXPECT_TRUE(OfType(0xFE02));
}

TEST(RPXModule, ExpandsWhatZlibDeflates) {
  const Bytes Long = longConstants();
  for (const int Level : {Z_NO_COMPRESSION, Z_BEST_SPEED, Z_BEST_COMPRESSION}) {
    SCOPED_TRACE(Level);
    TestModule M = program();
    M.Sections[Constants].Data = Long;
    M.Sections[Constants].Address = 0x10010000;
    M.Sections[Constants].Flags |= kCompressed;
    // The names, the symbols and the relocations are compressed as well.
    for (const unsigned Each :
         {unsigned(SectionNames), unsigned(SymbolNames), unsigned(SymbolTable),
          unsigned(TextRelocations)})
      M.Sections[Each].Flags |= kCompressed;
    M.Sections[Constants].Stored = deflated(Long, Level);
    llvm::Expected<rpx::Module> Read = rpx::readRPX(M.file());
    ASSERT_TRUE(static_cast<bool>(Read)) << llvm::toString(Read.takeError());
    const rpx::Section &S = Read->Sections[Constants];
    EXPECT_EQ(S.Name, ".rodata");
    EXPECT_EQ(S.Size, Long.size());
    EXPECT_EQ(S.FileSize, M.Sections[Constants].Stored->size());
    EXPECT_EQ(S.Data, Long);
    EXPECT_TRUE(S.Intact);
    EXPECT_EQ(Read->Symbols[Twice].Name, "twice");
    EXPECT_EQ(Read->Relocations.size(), 13u);
  }
}

TEST(RPXModule, RefusesAStreamThatIsNotTheSizeItStates) {
  const Bytes Long = longConstants(), Whole = deflated(Long);
  const auto Failure = [&](const std::function<void(Bytes &)> &Change) {
    return failureWith([&](TestModule &M) {
      M.Sections[Constants].Data = Long;
      M.Sections[Constants].Flags |= kCompressed;
      M.Sections[Constants].Stored = Whole;
      Change(*M.Sections[Constants].Stored);
    });
  };
  const std::string Misfit = "section .rodata does not expand to its ";
  EXPECT_EQ(Failure([](Bytes &) {}), "");
  const uint32_t Size = static_cast<uint32_t>(Long.size());
  for (const uint32_t Stated :
       {Size - 1, Size + 1, 1u, Size * 2, 0x7FFFFFFFu, 0xFFFFFFFFu})
    EXPECT_NE(Failure([&](Bytes &B) { put32(B, 0, Stated); }).find(Misfit),
              std::string::npos)
        << Stated;
  // The stream ends early, goes on, or holds something else.
  EXPECT_NE(Failure([](Bytes &B) { B.pop_back(); }).find(Misfit),
            std::string::npos);
  EXPECT_NE(Failure([](Bytes &B) { B.resize(B.size() / 2); }).find(Misfit),
            std::string::npos);
  EXPECT_NE(Failure([](Bytes &B) { B.push_back(0); }).find(Misfit),
            std::string::npos);
  EXPECT_NE(Failure([](Bytes &B) { B.back() ^= 1; }).find(Misfit),
            std::string::npos);
  EXPECT_NE(Failure([](Bytes &B) { B[4] = 0; }).find(Misfit),
            std::string::npos);
  EXPECT_NE(Failure([](Bytes &B) { B[B.size() / 2] ^= 0xFF; }).find(Misfit),
            std::string::npos);
  EXPECT_NE(Failure([](Bytes &B) {
              B.resize(3);
            }).find("compressed section .rodata has no size"),
            std::string::npos);
  EXPECT_NE(Failure([](Bytes &B) { B.resize(4); }).find(Misfit),
            std::string::npos);
  // Names are read before anything else is, and are no exception.
  EXPECT_NE(failureWith([](TestModule &M) {
              M.Sections[SectionNames].Flags |= kCompressed;
              M.Sections[SectionNames].Stored = Bytes{0, 0, 1, 0, 0x78, 0x9C};
            }).find("does not expand to its 0x100 bytes"),
            std::string::npos);
}

TEST(RPXModule, TakesNoMoreMemoryThanAModuleMayHold) {
  // The stream is long enough for the size it states, and the size is more
  // than the console has: nothing is expanded.
  const std::string Failure = failureWith([](TestModule &M) {
    Bytes Stored(0x110000);
    put32(Stored, 0, 0x40000001);
    M.Sections[Constants].Flags |= kCompressed;
    M.Sections[Constants].Stored = std::move(Stored);
  });
  EXPECT_NE(Failure.find("section .rodata would take it past the 0x40000000 "
                         "bytes a module may hold"),
            std::string::npos)
      << Failure;
  // Nor is room made for sections without bytes past it, together or alone.
  TestModule M = program();
  M.Sections[Zeros].ZeroFill = 0x40000000;
  EXPECT_NE(loadFailureOf(M).find("more than the 0x40000000 a module may hold"),
            std::string::npos);
  M = program();
  for (const uint32_t At : {0x20000000u, 0x50000000u, 0x80000000u}) {
    TestSection More = M.Sections[Zeros];
    More.Name = ".more";
    More.Address = At;
    More.ZeroFill = 0x18000000;
    M.add(More);
  }
  EXPECT_NE(loadFailureOf(M).find("more than the 0x40000000 a module may hold"),
            std::string::npos);
}

TEST(RPXModule, NamesTheSectionsWhoseBytesAreDamaged) {
  TestModule M = program();
  const Bytes Whole = M.file();
  // The text a program prints lies in the file as it is in memory.
  const std::string Greeting = "Hello";
  Bytes File = Whole;
  const auto At =
      std::search(File.begin(), File.end(), Greeting.begin(), Greeting.end());
  ASSERT_NE(At, File.end());
  *At = 'J';
  llvm::Expected<rpx::Module> Read = rpx::readRPX(File);
  ASSERT_TRUE(static_cast<bool>(Read)) << llvm::toString(Read.takeError());
  for (const rpx::Section &S : Read->Sections)
    EXPECT_EQ(S.Intact, S.Name != ".rodata") << S.Name;

  RPXLoader L;
  llvm::Expected<BinaryImage> Img =
      L.loadBuffer(buffer(File)->getMemBufferRef());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_TRUE(saysOf(*Img, "rpx.checksum", ".rodata"));
}

TEST(RPXModule, RefusesRecordsThatDoNotFitTheFile) {
  const Bytes Whole = program().file();
  const uint32_t Length = static_cast<uint32_t>(Whole.size());
  struct Case {
    size_t At;
    uint32_t Value;
    const char *Message;
  };
  const Case Cases[] = {
      // The file header: version, where the records are, their size and
      // their count beside the index of the names.
      {0x14, 2, "of an unknown version"},
      {0x20, 0, "section records are not in the file"},
      {0x20, Length, "section records are not in the file"},
      {0x20, Length - 1, "section records are not in the file"},
      {0x20, 0xFFFFFFFF, "section records are not in the file"},
      {0x2C, 32, "do not have 40 bytes"},
      {0x2C, 64, "do not have 40 bytes"},
      {0x30, 0xFFFFu << 16 | SectionNames, "65535 section records are not"},
      {0x30, SectionNames, "no section of section names"},
      {0x30, 1u << 16, "no section of section names"},
      {0x30, SectionCount << 16, "no section of section names"},
      {0x30, SectionCount << 16 | SectionCount, "no section of section names"},
      {0x30, SectionCount << 16 | 0xFFFF, "no section of section names"},
      {0x30, SectionCount << 16 | Constants, "no section of section names"},
      {0x30, (SectionCount - 1) << 16 | SectionNames,
       "last section but one is not that of its checksums"},
      // The records: type, flags, where the bytes are and how many.
      {recordAt(None, 1), llvm::ELF::SHT_PROGBITS,
       "first section record is of a section"},
      {recordAt(Information, 1), llvm::ELF::SHT_PROGBITS,
       "last section does not say how to load it"},
      {recordAt(Information, 2), kCompressed,
       "last section does not say how to load it"},
      {recordAt(Checksums, 1), llvm::ELF::SHT_PROGBITS,
       "last section but one is not that of its checksums"},
      {recordAt(Checksums, 2), kCompressed,
       "last section but one is not that of its checksums"},
      {recordAt(Checksums, 5), 4, "checksums are fewer than its sections"},
      {recordAt(Information, 5), 0x3F, "is too short"},
      {recordAt(Constants, 5), Length, "runs past the end of the file"},
      {recordAt(Constants, 5), 0xFFFFFFFF, "runs past the end of the file"},
      {recordAt(Constants, 4), 0xFFFFFFFF, "runs past the end of the file"},
      {recordAt(Constants, 4), Length, "runs past the end of the file"},
      {recordAt(Constants, 4), 0, "starts among the file's own records"},
      {recordAt(Constants, 4), kTable, "starts among the file's own records"},
      {recordAt(Constants, 0), 0x10000, "section #3 has no name"},
      {recordAt(Constants, 0), 0xFFFFFFFF, "section #3 has no name"},
      {recordAt(SymbolTable, 9), 8, "are not records of 8 bytes"},
      {recordAt(SymbolTable, 9), 0x30, "are not records of 48 bytes"},
      {recordAt(SymbolTable, 6), Constants, "have no section of names"},
      {recordAt(SymbolTable, 6), SectionCount, "have no section of names"},
      {recordAt(SymbolTable, 1), llvm::ELF::SHT_PROGBITS,
       "are by no symbols of the module"},
      {recordAt(TextRelocations, 9), 8, "are not records of 12 bytes"},
      {recordAt(TextRelocations, 6), SymbolNames,
       "are by no symbols of the module"},
      {recordAt(TextRelocations, 7), SectionCount, "are for no section"},
      {recordAt(TextRelocations, 7), 0xFFFFFFFF, "are for no section"},
      {recordAt(Constants, 1), llvm::ELF::SHT_SYMTAB,
       "has two tables of symbols"},
  };
  for (const Case &C : Cases) {
    Bytes File = Whole;
    put32(File, C.At, C.Value);
    const std::string Failure = failureOf(File);
    EXPECT_NE(Failure.find(C.Message), std::string::npos)
        << "at " << C.At << ", " << C.Value << ": " << Failure;
    // What the load dialog asks of the file alone may fit.
    llvm::Expected<rpx::Information> Info = rpx::readRPXInformation(File);
    if (!Info)
      EXPECT_EQ(llvm::toString(Info.takeError()), Failure);
  }
  // A module cut anywhere reads no byte that is not there.
  for (size_t Size = 0; Size < Whole.size(); ++Size)
    EXPECT_NE(failureOf(Bytes(Whole.begin(), Whole.begin() + Size)), "")
        << Size;
}

TEST(RPXModule, RefusesWhatDoesNotFitTogether) {
  using Change = std::function<void(TestModule &)>;
  const std::pair<Change, const char *> Cases[] = {
      {[](TestModule &M) { M.Symbols[Report].Value = kVariableImports; },
       "imported symbol 3, report, is outside section .fimport_coreinit"},
      {[](TestModule &M) { M.Symbols[Report].Value = kFunctionImports - 4; },
       "imported symbol 3, report, is outside section .fimport_coreinit"},
      {[](TestModule &M) { M.Sections[FunctionImports].Name = "coreinit"; },
       "the name of section coreinit is not that of imports from a library"},
      {[](TestModule &M) { M.Sections[FunctionImports].Name = ".fimport_"; },
       "the name of section .fimport_ is not that of imports from a library"},
      {[](TestModule &M) { put32(M.Sections[FunctionExports].Data, 0, 3); },
       "the exports in section .fexports run past its end"},
      {[](TestModule &M) {
         put32(M.Sections[FunctionExports].Data, 0, 0xFFFFFFFF);
       },
       "the exports in section .fexports run past its end"},
      {[](TestModule &M) { M.Sections[FunctionExports].Data.resize(7); },
       "the exports in section .fexports run past its end"},
      {[](TestModule &M) {
         put32(M.Sections[FunctionExports].Data, 12, 0x200);
       },
       "export 0 of section .fexports has no name"},
      {[](TestModule &M) { M.Sections[FunctionExports].Data.pop_back(); },
       "export 0 of section .fexports has no name"},
      {[](TestModule &M) { M.OfText[0].Symbol = 99; },
       "the relocation at 0x200000C names no symbol of the module"},
      {[](TestModule &M) { M.OfText[0].Symbol = 0xFFFFFF; },
       "the relocation at 0x200000C names no symbol of the module"},
      {[](TestModule &M) { M.OfText[0].Address = kData; },
       "the relocation at 0x10000100 is outside section .text"},
      {[](TestModule &M) { M.OfText[0].Address = kText - 1; },
       "the relocation at 0x1FFFFFF is outside section .text"},
      {[](TestModule &M) { M.OfText[0].Address = kText + 0x5C; },
       "the relocation at 0x200005C is outside section .text"},
  };
  for (const auto &[Changed, Message] : Cases) {
    const std::string Failure = failureWith(Changed);
    EXPECT_NE(Failure.find(Message), std::string::npos)
        << Message << ": " << Failure;
  }
}

TEST(RPXModule, PassesOverWhatTheConsoleDoes) {
  // A name that is none of the module's, a symbol in a section it does not
  // have, and relocations for a section the tools dropped.
  TestModule M = program();
  M.add(TestSymbol{"lost", kData + 4, 4, 0x11, 0x200});
  M.add(TestSection{".rela.debug_info",
                    llvm::ELF::SHT_RELA,
                    0,
                    0,
                    {},
                    SymbolTable,
                    None,
                    0,
                    {{0x1234, 1, 0x7FFFFF}}});
  Bytes File = M.file();
  const uint32_t Symbols =
      llvm::support::endian::read32be(File.data() + recordAt(SymbolTable, 4));
  put32(File, Symbols + Table * 16, 0x00100000);
  llvm::Expected<rpx::Module> Read = rpx::readRPX(File);
  ASSERT_TRUE(static_cast<bool>(Read)) << llvm::toString(Read.takeError());
  EXPECT_EQ(Read->Symbols[Table].Name, "");
  EXPECT_EQ(Read->Relocations.size(), 13u);
  EXPECT_EQ(Read->Remarks,
            (std::vector<std::string>{
                "symbols whose names are not in the module: 1",
                "symbols in sections the module does not have: 1"}));
  RPXLoader L;
  llvm::Expected<BinaryImage> Img =
      L.loadBuffer(buffer(File)->getMemBufferRef());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_TRUE(saysOf(*Img, "rpx.symbol", "whose names are not"));
  EXPECT_TRUE(saysOf(*Img, "rpx.symbol", "in sections the module does not"));
  EXPECT_EQ(Img->findSymbolAt(kData + 4), nullptr);

  // The sections stand where their addresses say, aligned to what they state
  // or not: no alignment there is a reason to refuse a module.
  File = program().file();
  uint32_t Alignment = 3;
  for (unsigned I = 0; I < SectionCount; ++I, Alignment = ~Alignment * 5)
    put32(File, recordAt(I, 8), Alignment);
  llvm::Expected<BinaryImage> Aligned =
      L.loadBuffer(buffer(File)->getMemBufferRef());
  ASSERT_TRUE(static_cast<bool>(Aligned))
      << llvm::toString(Aligned.takeError());
  EXPECT_NE(named(*Aligned, ".rodata"), nullptr);

  // A section said to expand to nothing has no bytes.
  M = program();
  M.Sections[Constants].Flags |= kCompressed;
  M.Sections[Constants].Stored = Bytes{0, 0, 0, 0, 1, 2, 3};
  Read = rpx::readRPX(M.file());
  ASSERT_TRUE(static_cast<bool>(Read)) << llvm::toString(Read.takeError());
  EXPECT_EQ(Read->Sections[Constants].Size, 0u);
  EXPECT_TRUE(Read->Sections[Constants].Data.empty());

  // A section symbol stands at the start of a section of imports, and a
  // symbol there need not have a name.
  M = program();
  M.add(TestSymbol{"", kFunctionImports, 0, 0x03, FunctionImports});
  M.add(TestSymbol{"", kFunctionImports + 0x20, 0, 0x03, FunctionImports});
  Read = rpx::readRPX(M.file());
  ASSERT_TRUE(static_cast<bool>(Read)) << llvm::toString(Read.takeError());
  EXPECT_EQ(Read->Imports.size(), 3u);
}

TEST(RPXModule, ReadsOrRefusesWhateverBytesItGets) {
  // A module with every kind of section, each compressed or not, changed at
  // random places: whatever the reader makes of it, it says so.
  TestModule M = program();
  for (const unsigned Each :
       {unsigned(Data), unsigned(TextRelocations), unsigned(VariableExports),
        unsigned(SymbolTable), unsigned(SymbolNames), unsigned(SectionNames)})
    M.Sections[Each].Flags ^= kCompressed;
  const Bytes Seeds[] = {program().file(), M.file()};
  constexpr uint32_t Telling[] = {
      0,          1,          3,          4,          12,         16,
      40,         52,         0x40,       0x7F,       0x80,       0xFF,
      0x100,      0xFFFF,     0x10000,    0x01FFFFFC, 0x02000000, 0x08000000,
      0x10000000, 0x7FFFFFFF, 0x80000000, 0x80000001, 0x80000002, 0x80000003,
      0x80000004, 0xBFFFFFFF, 0xC0000000, 0xFFFFFFFC, 0xFFFFFFFE, 0xFFFFFFFF};
  std::mt19937 Random(20261227);
  const auto Below = [&](size_t Bound) { return Random() % Bound; };
  size_t Loaded = 0, Refused = 0;
  for (unsigned Round = 0; Round < 6000; ++Round) {
    Bytes File = Seeds[Round % std::size(Seeds)];
    const size_t Records = kTable + SectionCount * kRecord;
    for (size_t Changes = 1 + Below(3); Changes; --Changes) {
      // Half of the changes are to the records, on which all else rests.
      const size_t At = Below(2) ? Below(Records) : Below(File.size());
      switch (Below(4)) {
      case 0:
        File[At] = static_cast<uint8_t>(Random());
        break;
      case 1:
        File[At] ^= static_cast<uint8_t>(1u << Below(8));
        break;
      case 2:
        put32(File, (At & ~size_t(3)) % (File.size() - 3),
              Telling[Below(std::size(Telling))]);
        break;
      default:
        put32(File, (At & ~size_t(3)) % (File.size() - 3),
              static_cast<uint32_t>(Below(File.size() + 8)));
        break;
      }
    }
    if (!Below(16))
      File.resize(Below(File.size()));
    if (llvm::Expected<rpx::Information> Info = rpx::readRPXInformation(File);
        !Info)
      llvm::consumeError(Info.takeError());
    llvm::Expected<rpx::Module> Read = rpx::readRPX(File);
    if (!Read) {
      EXPECT_FALSE(llvm::toString(Read.takeError()).empty());
      ++Refused;
      continue;
    }
    // A section without bytes may well take a gibibyte: that is the
    // console's to refuse, and not this test's to wait for.
    uint64_t InMemory = 0;
    for (const rpx::Section &S : Read->Sections)
      InMemory += S.Size;
    if (InMemory > 0x1000000)
      continue;
    RPXLoader L;
    llvm::Expected<BinaryImage> Img =
        L.loadBuffer(buffer(File)->getMemBufferRef());
    if (!Img) {
      EXPECT_FALSE(llvm::toString(Img.takeError()).empty());
      ++Refused;
      continue;
    }
    ++Loaded;
    for (const Segment &S : Img->Segments)
      ASSERT_EQ(S.Data.size(), S.Size);
  }
  // Both happen, or the changes are none to speak of.
  EXPECT_GT(Loaded, 1000u);
  EXPECT_GT(Refused, 1000u);
}

//===----------------------------------------------------------------------===//
// Loading
//===----------------------------------------------------------------------===//

TEST(RPXLoader, PlacesTheSectionsAndWhatTheyImport) {
  llvm::Expected<BinaryImage> Img = load(program());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(Img->Arch, Arch::PPC32);
  EXPECT_EQ(Img->Bits, Bitness::Bits32);
  EXPECT_EQ(Img->abiFormat(), BinaryFormat::ELF);
  EXPECT_EQ(Img->Base, kText);
  EXPECT_EQ(Img->Entry, kText);
  ASSERT_EQ(Img->LoadDiagnostics.size(), 1u);
  EXPECT_EQ(Img->LoadDiagnostics[0].Code, "rpx.undefined");
  EXPECT_EQ(Img->LoadDiagnostics[0].Message,
            "routines that code branches to and no library defines: maybe");
  EXPECT_TRUE(Img->UnappliedCodeRelocations.empty());

  // What only the console's loader reads is not in memory.
  ASSERT_EQ(Img->Sections.size(), 5u);
  ASSERT_TRUE(named(*Img, ".text") && named(*Img, ".rodata") &&
              named(*Img, ".data") && named(*Img, ".bss"));
  EXPECT_TRUE(named(*Img, ".text")->isExecutable());
  EXPECT_FALSE(named(*Img, ".text")->isWritable());
  // The module marks both for writing; the name says one holds constants.
  EXPECT_FALSE(named(*Img, ".rodata")->isWritable());
  EXPECT_TRUE(named(*Img, ".data")->isWritable());
  EXPECT_EQ(named(*Img, ".bss")->Size, 0x40u);

  // The imports have places of their own behind the code, and every word
  // that refers to one has its address.
  const va_t Report = importAt(*Img, "report"),
             Finish = importAt(*Img, "finish");
  ASSERT_TRUE(Report && Finish);
  EXPECT_GE(Report, kText + 0x5C);
  EXPECT_LT(Report, kConstants);
  EXPECT_EQ(Img->Imports[0].Module, "coreinit");
  EXPECT_EQ(Img->ObjectExternDataSymbols.size(), 1u);
  const auto &[Counter, Of] = *Img->ObjectExternDataSymbols.begin();
  EXPECT_EQ(Of.Name, "counter");
  EXPECT_EQ(wordAt(*Img, kData), kTwice);
  EXPECT_EQ(wordAt(*Img, kData + 4), Finish);
  EXPECT_EQ(wordAt(*Img, kData + 8), Counter + 4);
  EXPECT_EQ(wordAt(*Img, kData + 12), 7u);
  EXPECT_EQ(wordAt(*Img, kText + 0x1C), branch(kText + 0x1C, Finish, true));
  EXPECT_EQ(wordAt(*Img, kText + 0x14) & 0xFFFF, (Counter + 0x8000) >> 16);
  EXPECT_EQ(wordAt(*Img, kText + 0x18) & 0xFFFF, Counter & 0xFFFF);
  // What nothing defines is zero, but a branch there names its routine.
  const va_t Maybe = importAt(*Img, "maybe");
  ASSERT_TRUE(Maybe);
  EXPECT_EQ(wordAt(*Img, kAsks), 0x3D200000u);
  EXPECT_EQ(wordAt(*Img, kAsks + 4), 0x39290000u);
  EXPECT_EQ(wordAt(*Img, kAsks + 0x10), branch(kAsks + 0x10, Maybe, false));
  EXPECT_EQ(wordAt(*Img, kText + 0x0C), 0x48000025u);

  // An instruction with the high half of an address says which address it
  // is, and the section that is in.
  const auto &Halves = Img->InstructionPageAddressFragments;
  ASSERT_EQ(Halves.size(), 2u);
  ASSERT_TRUE(Halves.count(kText + 0x14) && Halves.count(kStub));
  EXPECT_EQ(Halves.at(kText + 0x14).TargetVA, Counter);
  EXPECT_EQ(Halves.at(kText + 0x14).TargetOwnerVA,
            Img->layoutAddressOwner(Counter));
  EXPECT_EQ(Halves.at(kStub).TargetVA, Report);

  // The linker's stub is the function it jumps to.
  ASSERT_TRUE(Img->ImportStubIndices.count(kStub));
  EXPECT_EQ(Img->Imports[Img->ImportStubIndices.at(kStub)].Name, "report");
  EXPECT_TRUE(Img->CodePtrRelocSlots.count(kData));
  EXPECT_FALSE(Img->CodePtrRelocSlots.count(kData + 12));

  ASSERT_EQ(Img->Exports.size(), 2u);
  EXPECT_EQ(Img->Exports[0].Name, "twice");
  EXPECT_EQ(Img->Exports[1].Name, "table");
  const Symbol *Entry = Img->findSymbolAt(kText);
  ASSERT_NE(Entry, nullptr);
  EXPECT_EQ(Entry->Name, "start");
  EXPECT_TRUE(Entry->IsFunc);
}

TEST(RPXLoader, HoldsAllThatACompressedSectionExpandsTo) {
  // The section takes a hundredth of its size in the file. All of it is
  // initialized, and none of it is where the file says its bytes are.
  const Bytes Long = longConstants();
  TestModule M = program();
  M.Sections[Constants].Data = Long;
  M.Sections[Constants].Address = 0x10010000;
  M.Sections[Constants].Flags |= kCompressed;
  M.Sections[Constants].Stored = deflated(Long);
  ASSERT_LT(M.Sections[Constants].Stored->size() * 100, Long.size());
  llvm::Expected<BinaryImage> Img = load(M);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  const Section *S = named(*Img, ".rodata");
  ASSERT_NE(S, nullptr);
  EXPECT_EQ(S->Size, Long.size());
  EXPECT_EQ(S->FileSz, Long.size());
  const uint8_t *Mapped = Img->readVA(S->VA, Long.size());
  ASSERT_NE(Mapped, nullptr);
  EXPECT_EQ(Bytes(Mapped, Mapped + Long.size()), Long);
  const va_t Last = S->VA + Long.size() - kLastText.size() - 1;
  EXPECT_TRUE(Img->readOnlyAfterRelocations(Last, kLastText.size()));
  EXPECT_EQ(Img->vaToFileOffset(S->VA), InvalidVA);
  EXPECT_EQ(Img->vaToFileOffset(Last), InvalidVA);
  // The bytes of a plain section are the file's.
  const uint64_t DataAt = Img->vaToFileOffset(kData + 12);
  ASSERT_NE(DataAt, InvalidVA);
  EXPECT_EQ(Img->fileOffsetToVA(DataAt), kData + 12);
  EXPECT_EQ(llvm::support::endian::read32be(Img->Raw.data() + DataAt), 7u);
}

TEST(RPXLoader, AppliesTheRelocationsWhateverTheFileHolds) {
  // Every word changed by a relocation holds something else in the file.
  TestModule M = program();
  for (const auto &[Section, Relocations] :
       {std::pair(unsigned(Text), &M.OfText),
        std::pair(unsigned(Data), &M.OfData)})
    for (const TestRelocation &R : *Relocations) {
      const size_t At = R.Address - M.Sections[Section].Address;
      if (R.Type == llvm::ELF::R_PPC_REL24)
        M.Sections[Section].Data[At + 2] ^= 0x10;
      else
        M.Sections[Section].Data[At] ^= 0x10;
    }
  llvm::Expected<BinaryImage> Changed = load(M), Plain = load(program());
  ASSERT_TRUE(static_cast<bool>(Changed))
      << llvm::toString(Changed.takeError());
  ASSERT_TRUE(static_cast<bool>(Plain)) << llvm::toString(Plain.takeError());
  ASSERT_EQ(Changed->Segments.size(), Plain->Segments.size());
  for (size_t I = 0; I < Plain->Segments.size(); ++I)
    EXPECT_EQ(Changed->Segments[I].Data, Plain->Segments[I].Data)
        << Plain->Segments[I].Name;
  EXPECT_TRUE(saysOf(*Changed, "rpx.relocation", "held something other"));
  EXPECT_FALSE(saysOf(*Plain, "rpx.relocation", "held something other"));
}

TEST(RPXLoader, AppliesEachKindOfRelocation) {
  using namespace llvm::ELF;
  constexpr uint32_t kTo = kData + 0x8;
  struct Case {
    uint8_t Type;
    uint32_t Before, After;
    /// Where in the word the relocation is.
    uint32_t At = 0;
  };
  // Each is of a word of `start` that no other relocation names.
  constexpr uint32_t kWord = kText + 0x24;
  const Case Cases[] = {
      {R_PPC_ADDR32, 0, kTo},
      {R_PPC_ADDR16_LO, 0x38630000, 0x38630000 | (kTo & 0xFFFF), 2},
      {R_PPC_ADDR16_HI, 0x3C600000, 0x3C600000 | kTo >> 16, 2},
      {R_PPC_ADDR16_HA, 0x3C600000, 0x3C600000 | (kTo + 0x8000) >> 16, 2},
      {253, 0x38630000, 0x38630000 | ((kTo - kWord - 2) & 0xFFFF), 2},
      {252, 0x3C600000, 0x3C600000 | (kTo - kWord - 2) >> 16, 2},
      {251, 0x3C600000, 0x3C600000 | (kTo - kWord - 2 + 0x8000) >> 16, 2},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(unsigned(C.Type));
    TestModule M = program();
    put32(M.Sections[Text].Data, kWord - kText, C.Before);
    M.OfText.push_back({kWord + C.At, C.Type, Table, 8});
    llvm::Expected<BinaryImage> Img = load(M);
    ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
    EXPECT_EQ(wordAt(*Img, kWord), C.After);
    EXPECT_TRUE(Img->UnappliedCodeRelocations.empty());
  }

  // A conditional branch reaches 32 KiB, and none goes farther by itself.
  TestModule M = program();
  put32(M.Sections[Text].Data, kWord - kText, 0x4D820000);
  M.OfText.push_back({kWord, R_PPC_REL14, Twice});
  llvm::Expected<BinaryImage> Near = load(M);
  ASSERT_TRUE(static_cast<bool>(Near)) << llvm::toString(Near.takeError());
  EXPECT_EQ(wordAt(*Near, kWord), 0x4D820000u | (kTwice - kWord));
  M.OfText.back().Addend = 0x10000;
  llvm::Expected<BinaryImage> Distant = load(M);
  ASSERT_TRUE(static_cast<bool>(Distant))
      << llvm::toString(Distant.takeError());
  EXPECT_EQ(wordAt(*Distant, kWord), 0x4D820000u);
  EXPECT_TRUE(Distant->UnappliedCodeRelocations.count(kWord));

  // An offset into the thread-local storage is the value of its symbol, and
  // which module has it only the system knows.
  M = program();
  const uint32_t Slot = M.add(TestSymbol{"slot", 0x30, 4, 0x16, Data});
  M.OfData.push_back({kData + 12, R_PPC_DTPREL32, Slot, 4});
  llvm::Expected<BinaryImage> Local = load(M);
  ASSERT_TRUE(static_cast<bool>(Local)) << llvm::toString(Local.takeError());
  EXPECT_EQ(wordAt(*Local, kData + 12), 0x34u);
  EXPECT_EQ(Local->findSymbolAt(0x30), nullptr);
  M.OfData.back().Type = R_PPC_DTPMOD32;
  Local = load(M);
  ASSERT_TRUE(static_cast<bool>(Local)) << llvm::toString(Local.takeError());
  EXPECT_EQ(wordAt(*Local, kData + 12), 7u);
  EXPECT_TRUE(saysOf(*Local, "rpx.relocation", "of type 68"));
}

TEST(RPXLoader, FindsSmallDataFromTheBaseItsInstructionNames) {
  // lwz r3, table@sda21(rN) instead of the first call of start.
  constexpr uint32_t kWord = kText + 0x0C, kLoad = 0x80600000;
  const auto Loaded = [&](unsigned Register,
                          const std::function<void(TestModule &)> &Change) {
    TestModule M = program();
    put32(M.Sections[Text].Data, kWord - kText, kLoad | Register << 16);
    M.OfText[0] = {kWord, 109, Table, 4};
    Change(M);
    llvm::Expected<BinaryImage> Img = load(M);
    if (!Img) {
      ADD_FAILURE() << llvm::toString(Img.takeError());
      return 0u;
    }
    const uint32_t Word = wordAt(*Img, kWord);
    // An instruction the loader leaves is one no route reads.
    EXPECT_EQ(Img->UnappliedCodeRelocations.count(kWord),
              Word == (kLoad | Register << 16) ? 1u : 0u);
    return Word;
  };
  const auto Bases = [](uint32_t First, uint32_t Second) {
    return [=](TestModule &M) {
      M.SmallDataBase = First;
      M.SmallData2Base = Second;
    };
  };
  const auto Near = Bases(kData + 0x8000, kData - 0x100);
  EXPECT_EQ(Loaded(13, Near), 0x806D8004u); // lwz r3, -0x7FFC(r13)
  EXPECT_EQ(Loaded(2, Near), 0x80620104u);  // lwz r3, 0x104(r2)
  // Out of reach of the base it names, though the other would do.
  EXPECT_EQ(Loaded(13, Bases(0x20000000, kData)), 0x806D0000u);
  EXPECT_EQ(Loaded(2, Bases(kData, 0x20000000)), 0x80620000u);
  EXPECT_EQ(Loaded(0, Near), 0x80600000u);
  // Without a base the address stands for itself.
  EXPECT_EQ(Loaded(0,
                   [](TestModule &M) {
                     M.OfText[0].Symbol = NoSymbol;
                     M.OfText[0].Addend = 0x10;
                   }),
            0x80600010u);
  EXPECT_EQ(Loaded(5, Near), 0x80650000u);
  // A library has no base of its own in either register.
  EXPECT_EQ(Loaded(13,
                   [&](TestModule &M) {
                     Near(M);
                     M.Flags = 0;
                   }),
            0x806D0000u);
}

TEST(RPXLoader, ARelocationItCannotApplyCostsOnlyItsFunction) {
  TestModule M = program();
  M.OfText.push_back({kTwice, 200, Table});
  M.OfData.push_back({kData + 12, 200, Table});
  llvm::Expected<BinaryImage> Img = load(M);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(wordAt(*Img, kTwice), 0x5463083Cu);
  EXPECT_EQ(wordAt(*Img, kData + 12), 7u);
  EXPECT_TRUE(saysOf(*Img, "rpx.relocation",
                     "relocations left as the file has their words: 2, the "
                     "first at 0x2000030, of type 200"));
  ASSERT_EQ(Img->UnappliedCodeRelocations.size(), 1u);
  EXPECT_EQ(Img->UnappliedCodeRelocations.begin()->first, kTwice);
  EXPECT_EQ(Img->UnappliedCodeRelocations.begin()->second, 200u);
  const std::string Output = fastText(*Img);
  EXPECT_NE(Output.find("twice at 0x2000030 is left out"), std::string::npos)
      << Output;
  EXPECT_NE(Output.find("finish("), std::string::npos) << Output;
  EXPECT_FALSE(named(*Img, ".rodata")->isWritable());

  // Beside a word nobody knows, a section of constants is none.
  M = program();
  M.add(TestSection{".rela.rodata",
                    llvm::ELF::SHT_RELA,
                    0,
                    0,
                    {},
                    SymbolTable,
                    Constants,
                    0,
                    {{kConstants, 200, Table}}});
  // A field that goes on into the next instruction is part of both.
  M.OfText.push_back({kTwice + 2, llvm::ELF::R_PPC_ADDR32, Finish, 4});
  llvm::Expected<BinaryImage> Other = load(M);
  ASSERT_TRUE(static_cast<bool>(Other)) << llvm::toString(Other.takeError());
  EXPECT_TRUE(named(*Other, ".rodata")->isWritable());
  EXPECT_TRUE(Other->getSegmentFor(kConstants)->isWritable());
  EXPECT_EQ(Other->UnappliedCodeRelocations,
            (std::map<va_t, uint32_t>{{kTwice + 2, llvm::ELF::R_PPC_ADDR32},
                                      {kTwice + 4, llvm::ELF::R_PPC_ADDR32}}));
}

TEST(RPXLoader, RefusesSectionsThatCannotBe) {
  TestModule M = program();
  M.Sections[Data].Address = kConstants + 8;
  M.OfData.clear();
  EXPECT_NE(loadFailureOf(M).find("section .rodata runs into"),
            std::string::npos);
  M = program();
  M.Sections[Zeros].Address = 0xBFFFFFF0;
  EXPECT_NE(loadFailureOf(M).find("section .bss runs into"), std::string::npos);
  M = program();
  for (const unsigned Each : {Text, Constants, Data, Zeros})
    M.Sections[Each].Flags &= ~uint32_t(llvm::ELF::SHF_ALLOC);
  EXPECT_NE(loadFailureOf(M).find("it has nothing to load"), std::string::npos);
  // The places of what the module imports lie behind its code.
  M = program();
  M.Sections[Constants].Address = kText + 0x60;
  EXPECT_NE(loadFailureOf(M).find("no room behind its code"),
            std::string::npos);
}

TEST(RPXLoader, StartsAtCode) {
  TestModule M = program();
  for (const uint32_t Entry : {kConstants, 0u, 0xC0000000u, 0xFFFFFFFFu}) {
    M.Entry = Entry;
    M.Flags = 2;
    EXPECT_NE(loadFailureOf(M).find("is no code of the module"),
              std::string::npos)
        << Entry;
    // A library need not have a routine for the system to call.
    M.Flags = 0;
    EXPECT_EQ(loadFailureOf(M).empty(), Entry == 0) << Entry;
  }
  // The entry of a stripped module has the name IDA gives it.
  M = program();
  M.Symbols[Start].Name.clear();
  llvm::Expected<BinaryImage> Img = load(M);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  const Symbol *Entry = Img->findSymbolAt(kText);
  ASSERT_NE(Entry, nullptr);
  EXPECT_EQ(Entry->Name, "start");
}

TEST(RPXLoader, ThreadLocalStorageTakesNoneOfTheModulesMemory) {
  // Storage without bytes has the addresses of what follows it.
  using namespace llvm::ELF;
  for (const uint32_t Flag : {uint32_t(SHF_TLS), 0x04000000u}) {
    SCOPED_TRACE(Flag);
    TestModule M = program();
    TestSection Storage{".tbss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE | Flag,
                        kZeros};
    Storage.ZeroFill = 0x100;
    M.add(Storage);
    llvm::Expected<BinaryImage> Img = load(M);
    ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
    EXPECT_EQ(named(*Img, ".tbss"), nullptr);
    EXPECT_EQ(named(*Img, ".bss")->Size, 0x40u);
    // The bytes such storage starts with are in the module's memory.
    M.Sections[M.Sections.size() - 3] = {".tdata", SHT_PROGBITS,
                                         SHF_ALLOC | SHF_WRITE | Flag,
                                         kZeros + 0x40, words({1, 2})};
    Img = load(M);
    ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
    EXPECT_NE(named(*Img, ".tdata"), nullptr);
  }
}

TEST(RPXLoader, TellsApartWhatLibrariesNameAlike) {
  // Another library has a `report` as well, and gx2 a variable of the name.
  using namespace llvm::ELF;
  constexpr uint32_t kOther = 0xC0000600;
  TestModule M = program();
  TestSection Library = M.Sections[FunctionImports];
  Library.Name = ".fimport_nsysnet";
  Library.Address = kOther;
  const uint16_t Nsysnet = M.add(Library);
  const uint32_t Second =
      M.add(TestSymbol{"report", kOther + 0x10, 0, 0x12, Nsysnet});
  const uint32_t Variable = M.add(
      TestSymbol{"report", kVariableImports + 0x20, 0, 0x11, VariableImports});
  M.OfText[4].Symbol = Second;
  M.OfData[2] = {kData + 8, R_PPC_ADDR32, Variable};
  llvm::Expected<BinaryImage> Img = load(M);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  const va_t First = importAt(*Img, "report"),
             Other = importAt(*Img, "report@nsysnet");
  ASSERT_TRUE(First && Other);
  EXPECT_NE(First, Other);
  for (const Import &I : Img->Imports)
    EXPECT_EQ(I.Module, I.Name == "report@nsysnet" ? "nsysnet"
                        : I.Name == "maybe"        ? "extern"
                                                   : "coreinit")
        << I.Name;
  EXPECT_EQ(wordAt(*Img, kText + 0x1C), branch(kText + 0x1C, Other, true));
  EXPECT_EQ(Img->Imports[Img->ImportStubIndices.at(kStub)].Name, "report");
  const auto &Variables = Img->ObjectExternDataSymbols;
  const auto At = Variables.find(wordAt(*Img, kData + 8));
  ASSERT_NE(At, Variables.end());
  EXPECT_EQ(At->second.Name, "report@gx2");
}

TEST(RPXLoader, LeavesWordsPastWhatTheModuleImports) {
  // A place is one instruction or variable of another module: what lies
  // before it, or past a function, is not the module's to name.
  TestModule M = program();
  for (const int32_t Addend : {4, -4, 0x100}) {
    M.OfText[4].Addend = Addend;
    llvm::Expected<BinaryImage> Img = load(M);
    ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
    EXPECT_EQ(wordAt(*Img, kText + 0x1C), 0x4A000105u) << Addend;
    EXPECT_TRUE(Img->UnappliedCodeRelocations.count(kText + 0x1C)) << Addend;
  }
  M = program();
  M.OfData[2].Addend = -4;
  llvm::Expected<BinaryImage> Img = load(M);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(wordAt(*Img, kData + 8), kVariableImports + 0x18u + 4);
  EXPECT_TRUE(saysOf(*Img, "rpx.relocation", "of type 1"));

  // Where a library has its thread-local storage only the system knows.
  M = program();
  M.Symbols[Counter].Info = 0x16;
  Img = load(M);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_TRUE(Img->ObjectExternDataSymbols.empty());
  EXPECT_TRUE(Img->hasUnappliedCodeRelocation(kText + 0x14, 4));
  EXPECT_EQ(wordAt(*Img, kData + 8), kVariableImports + 0x18u + 4);
}

/// Where the jump at \p Address goes, as the console writes one: lis r11,
/// high; ori r11, r11, low; mtctr r11; bctr. Zero where there is none.
va_t jumpTarget(const BinaryImage &Img, va_t Address) {
  const uint32_t High = wordAt(Img, Address), Low = wordAt(Img, Address + 4);
  if (High >> 16 != 0x3D60 || Low >> 16 != 0x616B ||
      wordAt(Img, Address + 8) != 0x7D6903A6 ||
      wordAt(Img, Address + 12) != 0x4E800420)
    return 0;
  return High << 16 | (Low & 0xFFFF);
}

/// Where the branch at \p Address goes.
va_t branchTarget(const BinaryImage &Img, va_t Address) {
  return Address + llvm::SignExtend64<26>(wordAt(Img, Address) & 0x03FFFFFC);
}

TEST(RPXLoader, ReachesWhatIsFarThroughAJumpAsTheConsoleDoes) {
  llvm::Expected<BinaryImage> Img = load(farProgram());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_TRUE(Img->UnappliedCodeRelocations.empty());
  // The imports are behind the last of the code, near one section and far
  // from the other.
  const va_t Finish = importAt(*Img, "finish"), Maybe = importAt(*Img, "maybe");
  ASSERT_TRUE(Finish && Maybe);
  EXPECT_GT(Finish, kFar);
  EXPECT_EQ(branchTarget(*Img, kFar + 0x1C), Finish);
  // The first section goes to jumps before the code, the last to one behind.
  const va_t ToFar = branchTarget(*Img, kText + 0x0C),
             ToFinish = branchTarget(*Img, kText + 0x1C),
             ToMaybe = branchTarget(*Img, kAsks + 0x10),
             ToTwice = branchTarget(*Img, kFar + 0x0C);
  EXPECT_LT(ToFar, kText);
  EXPECT_LT(ToFinish, kText);
  EXPECT_LT(ToMaybe, kText);
  EXPECT_GT(ToTwice, Finish);
  EXPECT_EQ(jumpTarget(*Img, ToFar), kFar);
  EXPECT_EQ(jumpTarget(*Img, ToFinish), Finish);
  EXPECT_EQ(jumpTarget(*Img, ToMaybe), Maybe);
  EXPECT_EQ(jumpTarget(*Img, ToTwice), kTwice);
  EXPECT_EQ(Img->Base, kText - 0x30);
  // A jump to an import is that import.
  ASSERT_TRUE(Img->ImportStubIndices.count(ToFinish) &&
              Img->ImportStubIndices.count(ToMaybe));
  EXPECT_EQ(Img->Imports[Img->ImportStubIndices.at(ToFinish)].Name, "finish");
  EXPECT_EQ(Img->Imports[Img->ImportStubIndices.at(ToMaybe)].Name, "maybe");
  EXPECT_FALSE(Img->ImportStubIndices.count(ToFar));
  EXPECT_FALSE(Img->ImportStubIndices.count(ToTwice));
  for (const Section &S : Img->Sections)
    EXPECT_EQ(S.Name == "trampolines",
              S.VA < kText || (S.VA > Finish && S.VA < kConstants))
        << S.Name;

  // The branch keeps whether it links.
  EXPECT_EQ(wordAt(*Img, kText + 0x0C) & 3, 1u);
  EXPECT_EQ(wordAt(*Img, kAsks + 0x10) & 3, 0u);
  const std::string Output = fastText(*Img);
  EXPECT_NE(Output.find("finish("), std::string::npos) << Output;
  EXPECT_EQ(Output.find("left out:"), std::string::npos) << Output;
}

TEST(RPXLoader, LeavesABranchThatReachesNoRoomForAJump) {
  // What lies before the code ends where that starts.
  using namespace llvm::ELF;
  TestModule M = farProgram();
  TestSection Before{".before", SHT_PROGBITS, SHF_ALLOC | SHF_WRITE,
                     kText - 0x10, words({1, 2, 3, 4})};
  M.add(Before);
  llvm::Expected<BinaryImage> Img = load(M);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(wordAt(*Img, kText + 0x0C), 0x48000001u);
  EXPECT_TRUE(Img->UnappliedCodeRelocations.count(kText + 0x0C));
  EXPECT_TRUE(Img->UnappliedCodeRelocations.count(kText + 0x1C));
  EXPECT_FALSE(Img->UnappliedCodeRelocations.count(kFar + 0x0C));
  EXPECT_TRUE(saysOf(*Img, "rpx.relocation", "of type 10"));

  // Room for one jump is one jump's: the branches to one target share it.
  M = farProgram();
  Before.Address = kText - 0x20;
  M.add(Before);
  M.OfText[4].Symbol = M.OfText[0].Symbol;
  Img = load(M);
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  EXPECT_EQ(branchTarget(*Img, kText + 0x0C), kText - 0x10);
  EXPECT_EQ(branchTarget(*Img, kText + 0x1C), kText - 0x10);
  EXPECT_EQ(jumpTarget(*Img, kText - 0x10), kFar);
  EXPECT_TRUE(Img->UnappliedCodeRelocations.count(kAsks + 0x10));
}

TEST(RPXLoader, TheFastRouteNamesTheImports) {
  llvm::Expected<BinaryImage> Img = load(program());
  ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
  const std::string Output = fastText(*Img);
  // One call goes through the linker's stub, one straight to its place, and
  // neither place is listed as a function of the module.
  EXPECT_NE(Output.find("report("), std::string::npos) << Output;
  EXPECT_NE(Output.find("finish("), std::string::npos) << Output;
  EXPECT_EQ(Output.find("left out:"), std::string::npos) << Output;
  EXPECT_EQ(Output.find("// report at"), std::string::npos) << Output;
  EXPECT_EQ(Output.find("// finish at"), std::string::npos) << Output;
}

TEST(RPXLoader, IdentifyNamesAProgramOrALibraryAndALoadPicksTheLoader) {
  TestModule M = program();
  const auto OnDisk = [](const Bytes &File, const auto &Then) {
    llvm::SmallString<128> Path;
    ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("rpx", "rpx", Path));
    {
      std::ofstream Out(Path.str().str(), std::ios::binary);
      Out.write(reinterpret_cast<const char *>(File.data()), File.size());
    }
    Then(Path.str().str());
    llvm::sys::fs::remove(Path);
  };
  for (const bool Program : {true, false}) {
    SCOPED_TRACE(Program ? "program" : "library");
    M.Flags = Program ? 2 : 0;
    const Bytes File = M.file();
    OnDisk(File, [&](const std::string &Path) {
      const std::vector<LoadCandidate> Rows = identifyFile(Path);
      ASSERT_FALSE(Rows.empty());
      EXPECT_EQ(Rows[0].Row, LoadRow::RPX);
      EXPECT_EQ(Rows[0].Description,
                Program ? "Wii U program (RPX)" : "Wii U library (RPL)");
      EXPECT_TRUE(Rows[0].Loadable);
      EXPECT_TRUE(Rows[0].BigEndian);
      EXPECT_EQ(Rows[0].TheArch, Arch::PPC32);
      const auto Picked = Loader::create(Path);
      ASSERT_NE(dynamic_cast<RPXLoader *>(Picked.get()), nullptr);
      llvm::Expected<BinaryImage> Img = Picked->load(Path);
      ASSERT_TRUE(static_cast<bool>(Img)) << llvm::toString(Img.takeError());
      EXPECT_EQ(Img->Entry, kText);
    });
    // Bytes in memory choose the same loader.
    llvm::Expected<BinaryImage> InMemory =
        loadBinaryBuffer(buffer(File)->getMemBufferRef(), {});
    ASSERT_TRUE(static_cast<bool>(InMemory))
        << llvm::toString(InMemory.takeError());
    EXPECT_EQ(InMemory->Imports.size(), 3u);
  }
  // One that does not say how to load it is still named, with the reason.
  Bytes Broken = M.file();
  put32(Broken, recordAt(Information, 1), llvm::ELF::SHT_PROGBITS);
  OnDisk(Broken, [&](const std::string &Path) {
    const std::vector<LoadCandidate> Rows = identifyFile(Path);
    ASSERT_FALSE(Rows.empty());
    EXPECT_EQ(Rows[0].Row, LoadRow::RPX);
    EXPECT_EQ(Rows[0].Description, "Wii U module (RPX, RPL)");
    EXPECT_FALSE(Rows[0].Loadable);
    EXPECT_NE(Rows[0].Reason.find("does not say how to load it"),
              std::string::npos)
        << Rows[0].Reason;
  });
}

} // namespace
