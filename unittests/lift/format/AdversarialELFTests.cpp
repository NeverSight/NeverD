//===- AdversarialELFTests.cpp - ELF analysis with partial metadata ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Exercise the analysis reader on in-memory records. The program headers,
/// not the optional section directory, describe the bytes the CPU sees.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryLoading.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ELFTypes.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

using namespace llvm::ELF;
using llvm::object::ELF32LE;
using llvm::object::ELF64LE;

/// A small read-only view of the original header and a separate code view.
/// No host executable or file is created.
template <class ELFT = ELF64LE> struct ImageRecords {
  typename ELFT::Ehdr Header{};
  typename ELFT::Phdr Text{}, Data{};
  std::vector<uint8_t> Bytes;

  explicit ImageRecords(size_t Hops = 0) : Bytes(256) {
    std::memcpy(Header.e_ident, ElfMagic, 4);
    Header.e_ident[EI_CLASS] = ELFT::Is64Bits ? ELFCLASS64 : ELFCLASS32;
    Header.e_ident[EI_DATA] = ELFDATA2LSB;
    Header.e_ident[EI_VERSION] = EV_CURRENT;
    Header.e_type = ET_EXEC;
    Header.e_machine = ELFT::Is64Bits ? EM_X86_64 : EM_386;
    Header.e_version = EV_CURRENT;
    Header.e_ehsize = sizeof(Header);
    Header.e_phoff = sizeof(Header);
    Header.e_phentsize = sizeof(Text);
    Header.e_phnum = 2;
    Header.e_shentsize = sizeof(typename ELFT::Shdr);
    Header.e_entry = 0x1000;
    Text.p_type = PT_LOAD;
    Text.p_flags = PF_R | PF_X;
    Text.p_vaddr = Header.e_entry;
    Text.p_offset = Bytes.size();
    // An unconditional transfer to the next instruction has no other effect.
    for (size_t I = 0; I < Hops; ++I)
      Bytes.insert(Bytes.end(), {0xe9, 0, 0, 0, 0});
    // mov eax, 7; ret
    Bytes.insert(Bytes.end(), {0xb8, 7, 0, 0, 0, 0xc3});
    Text.p_filesz = Bytes.size() - Text.p_offset;
    Text.p_memsz = Text.p_filesz;
    Data.p_type = PT_LOAD;
    Data.p_flags = PF_R;
    Data.p_vaddr = 0x800000;
    Data.p_filesz = sizeof(Header);
    Data.p_memsz = Data.p_filesz;
  }

  llvm::MemoryBufferRef buffer() {
    std::memcpy(Bytes.data(), &Header, sizeof(Header));
    std::memcpy(Bytes.data() + sizeof(Header), &Text, sizeof(Text));
    std::memcpy(Bytes.data() + sizeof(Header) + sizeof(Text), &Data,
                sizeof(Data));
    return {llvm::toStringRef(Bytes), "analysis.elf"};
  }
};

template <class ELFT> void expectRecovered(ImageRecords<ELFT> &File) {
  const auto Buffer = File.buffer();
  const auto Original = File.Bytes;
  std::vector<LoadCandidate> Rows;
  ELFLoader::identify(Buffer, Rows);
  ASSERT_EQ(Rows.size(), 1u);
  EXPECT_TRUE(Rows.front().Loadable) << Rows.front().Reason;
  EXPECT_FALSE(llvm::toString(ELFLoader().validateBuffer(Buffer)).empty());

  auto Loaded = loadBinaryBuffer(Buffer);
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  EXPECT_EQ(File.Bytes, Original);
  EXPECT_EQ(Loaded->Raw, Original);
  EXPECT_EQ(Loaded->InputFileSHA256, sha256(Original));
  const auto *Mapped = Loaded->readVA(File.Data.p_vaddr, sizeof(File.Header));
  ASSERT_NE(Mapped, nullptr);
  EXPECT_EQ(std::memcmp(Mapped, Original.data(), sizeof(File.Header)), 0);
  EXPECT_TRUE(Loaded->Sections.empty());
  EXPECT_EQ(Loaded->Entry, 0x1000u);
  EXPECT_TRUE(Loaded->hasKnownFunctionEntryAt(Loaded->Entry));
  EXPECT_TRUE(Loaded->hasExecutableCodeOwnerRange(Loaded->Entry, 6));
  ASSERT_EQ(Loaded->LoadDiagnostics.size(), 1u);
  EXPECT_EQ(Loaded->LoadDiagnostics.front().Code, "elf.section_table_invalid");
  EXPECT_FALSE(Loaded->LoadDiagnostics.front().Message.empty());
}

TEST(AdversarialELF, NoSectionTableIsNotDamage) {
  ImageRecords<> File;
  for (unsigned EntrySize : {0u, unsigned(sizeof(ELF64LE::Shdr))}) {
    File.Header.e_shentsize = EntrySize;
    const auto Buffer = File.buffer();
    EXPECT_EQ(llvm::toString(ELFLoader().validateBuffer(Buffer)), "");
    auto Loaded = loadBinaryBuffer(Buffer);
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    EXPECT_TRUE(Loaded->Sections.empty());
    EXPECT_TRUE(Loaded->LoadDiagnostics.empty());
  }
}

TEST(AdversarialELF, ExtendedSectionCountAndStringIndexRemainReadable) {
  // The zero count with a nonzero offset refers to section zero, not to
  // a stripped table. Put the string table at the first reserved index.
  ImageRecords<ELF32LE> File;
  using Section = ELF32LE::Shdr;
  constexpr unsigned Count = SHN_LORESERVE + 1;
  constexpr unsigned Offset = 272;
  File.Header.e_shoff = Offset;
  File.Header.e_shnum = 0;
  File.Header.e_shstrndx = SHN_XINDEX;
  File.Bytes.resize(Offset + Count * sizeof(Section));
  Section Zero{};
  Zero.sh_size = Count;
  Zero.sh_link = Count - 1;
  std::memcpy(File.Bytes.data() + Offset, &Zero, sizeof(Zero));
  Section Names{};
  Names.sh_name = 1;
  Names.sh_type = SHT_STRTAB;
  Names.sh_offset = File.Bytes.size();
  constexpr char Strings[] = "\0.shstrtab";
  Names.sh_size = sizeof(Strings);
  std::memcpy(File.Bytes.data() + File.Bytes.size() - sizeof(Names), &Names,
              sizeof(Names));
  File.Bytes.insert(File.Bytes.end(), Strings, Strings + sizeof(Strings));
  const auto Buffer = File.buffer();
  EXPECT_EQ(llvm::toString(ELFLoader().validateBuffer(Buffer)), "");
  auto Image = loadBinaryBuffer(Buffer);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->Sections.size(), 1u);
  EXPECT_EQ(Image->Sections.front().Name, ".shstrtab");
  EXPECT_TRUE(Image->LoadDiagnostics.empty());
}

TEST(AdversarialELF, OrdinaryZeroFillIsStillReadable) {
  ImageRecords<> File;
  File.Data.p_memsz = 4096;
  auto Image = loadBinaryBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  const auto *End = Image->readVA(File.Data.p_vaddr + 4095, 1);
  ASSERT_NE(End, nullptr);
  EXPECT_EQ(*End, 0u);
  EXPECT_EQ(Image->readVA(File.Data.p_vaddr + 4095, 2), nullptr);
}

TEST(AdversarialELF, MissingDirectoryWithNonzeroCount) {
  ImageRecords<> File;
  File.Header.e_shnum = 1;
  expectRecovered(File);
  File.Header.e_shnum = 0xffff;
  File.Header.e_shentsize = 1;
  expectRecovered(File);
  File.Header.e_shnum = 0;
  File.Header.e_shentsize = 0;
  File.Header.e_shstrndx = SHN_XINDEX;
  expectRecovered(File);
}

TEST(AdversarialELF, BrokenDirectoryOrNamesInSharedObject) {
  ImageRecords<ELF32LE> File;
  File.Header.e_type = ET_DYN;
  File.Header.e_shoff = 192;
  File.Header.e_shnum = 1;
  File.Header.e_shstrndx = 2;
  expectRecovered(File);
  File.Header.e_shstrndx = SHN_UNDEF;
  File.Header.e_shoff = File.Bytes.size();
  expectRecovered(File);
  File.Header.e_shoff = 192;
  File.Header.e_shentsize = 1;
  expectRecovered(File);
  File.Header.e_shentsize = sizeof(ELF32LE::Shdr);
  File.Header.e_shnum = 0;
  expectRecovered(File);
  File.Header.e_shoff = UINT32_MAX;
  expectRecovered(File);
}

TEST(AdversarialELF, UnreadableSectionNameTableDropsTheDirectory) {
  ImageRecords<> File;
  File.Header.e_shoff = 272;
  File.Header.e_shnum = 2;
  File.Header.e_shstrndx = 1;
  ELF64LE::Shdr Names{};
  Names.sh_type = SHT_STRTAB;
  File.Bytes.resize(272 + 2 * sizeof(Names));
  Names.sh_offset = File.Bytes.size();
  Names.sh_size = 1;
  std::memcpy(File.Bytes.data() + 272 + sizeof(Names), &Names, sizeof(Names));
  expectRecovered(File);
}

TEST(AdversarialELF, InvalidSectionDataIsNotADirectoryError) {
  ImageRecords<> File;
  File.Header.e_shoff = 272;
  File.Header.e_shnum = 2;
  ELF64LE::Shdr Section{};
  Section.sh_type = SHT_PROGBITS;
  File.Bytes.resize(272 + 2 * sizeof(Section));
  Section.sh_offset = File.Bytes.size();
  Section.sh_size = 1;
  std::memcpy(File.Bytes.data() + 272 + sizeof(Section), &Section,
              sizeof(Section));
  auto Loaded = loadBinaryBuffer(File.buffer());
  ASSERT_FALSE(bool(Loaded));
  EXPECT_NE(llvm::toString(Loaded.takeError()).find("section file range"),
            std::string::npos);
}

TEST(AdversarialELF, DirectoryRecoveryStillRequiresTheNativeProfile) {
  ImageRecords<> File;
  File.Header.e_machine = EM_RISCV;
  File.Header.e_shoff = File.Bytes.size();
  File.Header.e_shnum = 1;
  expectRecovered(File);
  auto Reject = [&] {
    const auto Buffer = File.buffer();
    std::vector<LoadCandidate> Rows;
    ELFLoader::identify(Buffer, Rows);
    ASSERT_EQ(Rows.size(), 1u);
    EXPECT_FALSE(Rows.front().Loadable);
    auto Loaded = loadBinaryBuffer(Buffer);
    ASSERT_FALSE(bool(Loaded));
    EXPECT_NE(llvm::toString(Loaded.takeError()).find("RISC-V"),
              std::string::npos);
  };
  File.Header.e_flags = EF_RISCV_RVE;
  Reject();
  // Losing names is not permission to ignore a readable ISA attribute.
  File.Header.e_flags = 0;
  File.Header.e_shoff = 272;
  File.Header.e_shnum = 2;
  File.Header.e_shstrndx = 3;
  ELF64LE::Shdr Attributes{};
  Attributes.sh_type = SHT_RISCV_ATTRIBUTES;
  File.Bytes.resize(272 + 2 * sizeof(Attributes));
  std::memcpy(File.Bytes.data() + 272 + sizeof(Attributes), &Attributes,
              sizeof(Attributes));
  Reject();
}

TEST(AdversarialELF, InvalidDirectoryCannotReplaceRequiredMetadata) {
  ImageRecords<> File;
  File.Header.e_shoff = File.Bytes.size();
  File.Header.e_shnum = 1;
  File.Header.e_type = ET_REL;
  auto Reject = [&] {
    const auto Buffer = File.buffer();
    std::vector<LoadCandidate> Rows;
    ELFLoader::identify(Buffer, Rows);
    ASSERT_EQ(Rows.size(), 1u);
    EXPECT_FALSE(Rows.front().Loadable);
    EXPECT_FALSE(Rows.front().Reason.empty());
    auto Loaded = loadBinaryBuffer(Buffer);
    EXPECT_FALSE(bool(Loaded));
    if (!Loaded)
      EXPECT_FALSE(llvm::toString(Loaded.takeError()).empty());
  };
  Reject();
  File.Header.e_type = ET_CORE;
  Reject();
  File.Header.e_type = ET_EXEC;
  File.Header.e_phnum = 0;
  Reject();
  File.Header.e_phnum = PN_XNUM;
  Reject();
  File.Header.e_phnum = 2;
  File.Header.e_phoff = 0;
  Reject();
  File.Header.e_phoff = UINT64_MAX;
  Reject();
  File.Header.e_phoff = sizeof(File.Header);
  File.Header.e_phentsize = 1;
  Reject();
  File.Header.e_phentsize = sizeof(File.Text);
  File.Text.p_filesz = 0;
  File.Data.p_filesz = 0;
  Reject();
  File.Text.p_type = PT_NULL;
  File.Data.p_type = PT_NULL;
  Reject();
}

TEST(AdversarialELF, BadLoadsStillFailWhenTheDirectoryIsInvalid) {
  ImageRecords<> File;
  File.Header.e_shoff = File.Bytes.size();
  File.Header.e_shnum = 1;
  auto Reject = [&] {
    const auto Buffer = File.buffer();
    std::vector<LoadCandidate> Rows;
    ELFLoader::identify(Buffer, Rows);
    ASSERT_EQ(Rows.size(), 1u);
    EXPECT_FALSE(Rows.front().Loadable);
    EXPECT_NE(Rows.front().Reason.find("PT_LOAD"), std::string::npos);
    auto Loaded = loadBinaryBuffer(Buffer);
    ASSERT_FALSE(bool(Loaded));
    EXPECT_NE(llvm::toString(Loaded.takeError()).find("PT_LOAD"),
              std::string::npos);
  };
  File.Text.p_memsz = 1;
  Reject();
  File.Text.p_memsz = File.Text.p_filesz;
  File.Text.p_offset = File.Bytes.size();
  Reject();
  File.Text.p_offset = 256;
  File.Data.p_vaddr = UINT64_MAX - 1;
  Reject();
}

TEST(AdversarialELF, RecoveryStillChecksTheInterpreter) {
  ImageRecords<> File;
  File.Header.e_shnum = 1;
  File.Data.p_type = PT_INTERP;
  File.Data.p_offset = 192;
  File.Data.p_filesz = 4;
  std::memcpy(File.Bytes.data() + 192, "/ld", 4);
  auto Loaded = loadBinaryBuffer(File.buffer());
  ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
  ASSERT_TRUE(Loaded->ELFMetadata);
  EXPECT_EQ(Loaded->ELFMetadata->Interpreter, "/ld");

  // The file-backed mapping is intact, but PT_INTERP lost its terminator.
  File.Data.p_filesz = 3;
  const auto Buffer = File.buffer();
  std::vector<LoadCandidate> Rows;
  ELFLoader::identify(Buffer, Rows);
  ASSERT_EQ(Rows.size(), 1u);
  EXPECT_FALSE(Rows.front().Loadable);
  EXPECT_NE(Rows.front().Reason.find("PT_INTERP"), std::string::npos);
  auto Invalid = loadBinaryBuffer(Buffer);
  ASSERT_FALSE(bool(Invalid));
  EXPECT_NE(llvm::toString(Invalid.takeError()).find("PT_INTERP"),
            std::string::npos);
}

TEST(AdversarialELF, LargeVirtualTailsOnlyKeepTheFilePrefix) {
  ImageRecords<> File;
  constexpr uint64_t Size = uint64_t{1} << 32;
  File.Data.p_memsz = Size;
  File.Data.p_flags = PF_R | PF_W;
  for (unsigned Prefix : {0u, unsigned(sizeof(File.Header))}) {
    File.Data.p_filesz = Prefix;
    auto Loaded = loadBinaryBuffer(File.buffer());
    ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
    const va_t Start = File.Data.p_vaddr;
    const auto *Segment = Loaded->getSegmentFor(Start);
    ASSERT_NE(Segment, nullptr);
    EXPECT_EQ(Segment->Size, Size);
    EXPECT_EQ(Segment->Data.size(), Prefix);
    EXPECT_TRUE(Loaded->containsVA(Start + Size - 1));
    EXPECT_FALSE(Loaded->containsVA(Start + Size));
    EXPECT_EQ(Loaded->readVA(Start + Prefix, 1), nullptr);
    EXPECT_EQ(Loaded->readVA(Start + Size - 1, 1), nullptr);
    EXPECT_FALSE(Loaded->hasExecutableCodeOwnerRange(Start + Size - 1, 1));
    EXPECT_TRUE(Loaded->LoadDiagnostics.empty());
  }
}

// Distinguish a change of input or rendered source from timing variation
// when comparing the JSON results of two builds.
void recordProjection(const BinaryImage &Image, llvm::StringRef Text) {
  ASSERT_TRUE(Image.InputFileSHA256);
  testing::Test::RecordProperty("input_sha256",
                                llvm::toHex(*Image.InputFileSHA256, true));
  testing::Test::RecordProperty(
      "source_sha256",
      llvm::toHex(sha256(llvm::arrayRefFromStringRef(Text)), true));
}

/// Check more than successful traversal: every instruction must be accounted
/// for and the value written after the last jump must reach the return.
void expectReturnSeven(const BinaryImage &Image, size_t Hops, bool Select,
                       bool StoresResult = false) {
  llvm::LLVMContext Context;
  PipelineOptions Options;
  if (Select)
    Options.OnlyFunctionEntries.insert(Image.Entry);
  auto Result = Pipeline().run(Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_EQ(Result.FunctionAudits.size(), 1u);
  const auto &Audit = Result.FunctionAudits.front();
  EXPECT_EQ(Audit.Disposition, PipelineFunctionDisposition::Accepted);
  const size_t Instructions = Hops + 2 + StoresResult;
  EXPECT_EQ(Audit.DecodedInstructions, Instructions);
  EXPECT_EQ(Audit.LiftedInstructions, Instructions);
  ASSERT_EQ(Result.LowFuncs.size(), 1u);
  const auto &Low = Result.LowFuncs.front();
  EXPECT_TRUE(Low.hasCompleteLiftCoverage());
  EXPECT_FALSE(Low.AnalysisOnly);
  size_t Transfers = 0, Stores = 0;
  for (const auto &Block : Low.Blocks) {
    for (const auto &Instruction : Block.InstructionBoundaries)
      if (Instruction.Control == LowInstructionControl::Branch) {
        EXPECT_EQ(Instruction.Immediate, Instruction.Address + 5);
        ++Transfers;
      }
    for (const auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::STORE)
        ++Stores;
  }
  EXPECT_EQ(Transfers, Hops);
  EXPECT_EQ(Stores, StoresResult ? 1u : 0u);
  EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
  ASSERT_EQ(Result.HighFuncs.size(), 1u);
  const auto &High = Result.HighFuncs.front();
  EXPECT_EQ(High.Entry, Image.Entry);
  EXPECT_EQ(llvm::count_if(High.Body,
                           [](const HighStmt &Stmt) {
                             return Stmt.Kind == StmtKind::Store;
                           }),
            StoresResult ? 1 : 0);
  CEmitterOptions Emit;
  Emit.Image = &Image;
  Emit.TheArch = Image.Arch;
  Emit.Format = Image.Format;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
  recordProjection(Image, Text);
  EXPECT_NE(Text.find("return 7;"), std::string::npos) << Text.substr(0, 1000);
}

TEST(AdversarialELF, DirectJumpsRetainTheirDestination) {
  ImageRecords<> File(1000);
  auto Image = loadBinaryBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  expectReturnSeven(*Image, 1000, true);
}

TEST(AdversarialELF, LongEntryChain) {
  ImageRecords<> File(50000);
  auto Image = loadBinaryBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  expectReturnSeven(*Image, 50000, true);
}

void expectArgumentStoreAfter(size_t Hops) {
  ImageRecords<> File(Hops);
  // mov [rdi], eax before the return. Observation must follow effects even
  // when the store address is an unknown incoming register.
  File.Bytes.insert(File.Bytes.end() - 1, {0x89, 0x07});
  File.Text.p_filesz = File.Bytes.size() - File.Text.p_offset;
  File.Text.p_memsz = File.Text.p_filesz;
  auto Image = loadBinaryBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  expectReturnSeven(*Image, Hops, true, /*StoresResult=*/true);
}

TEST(AdversarialELF, DirectJumpsBeforeArgumentStore) {
  expectArgumentStoreAfter(1000);
}

TEST(AdversarialELF, LongEntryChainBeforeArgumentStore) {
  expectArgumentStoreAfter(50000);
}

TEST(AdversarialELF, SparseImageWithDamagedDirectoryAndLongEntryChain) {
  ImageRecords<> File(50000);
  File.Header.e_shnum = 0xffff;
  File.Header.e_shentsize = 1;
  File.Data.p_memsz = uint64_t{1} << 32;
  File.Data.p_filesz = 0;
  File.Data.p_flags = PF_R | PF_W;
  auto Image = loadBinaryBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->LoadDiagnostics.size(), 1u);
  EXPECT_EQ(Image->LoadDiagnostics.front().Code, "elf.section_table_invalid");
  expectReturnSeven(*Image, 50000, false);
}

TEST(AdversarialELF, LongEntryChainProducesVerifiedLLVMSource) {
  ImageRecords<> File(50000);
  auto Image = loadBinaryBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.LiftMode = true;
  Options.SourceProjection = true;
  Options.OnlyFunctionEntries = {Image->Entry};
  auto Result = Pipeline().run(*Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_TRUE(Result.LlvmModule);
  ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
  CEmitterOptions Emit;
  Emit.Image = &*Image;
  Emit.TheArch = Image->Arch;
  Emit.Format = Image->Format;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, Emit));
  recordProjection(*Image, Text);
  EXPECT_NE(Text.find("return 7;"), std::string::npos) << Text.substr(0, 1000);
}

TEST(AdversarialELF, FastReadsTheEndOfTheChain) {
  ImageRecords<> File(50000);
  auto Image = loadBinaryBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  fast::FastDecompileOutput Output;
  fast::FastDecompileStats Stats;
  const std::pair<va_t, std::string> Functions[] = {{Image->Entry, "entry"}};
  auto E = fast::fastDecompileFunctions(*Image, Functions, Output, &Stats);
  ASSERT_FALSE(bool(E)) << llvm::toString(std::move(E));
  ASSERT_EQ(Output.Functions.size(), 1u);
  const auto &F = Output.Functions.front();
  ASSERT_TRUE(F.LeftOut.empty()) << F.LeftOut;
  EXPECT_FALSE(F.Partial);
  EXPECT_EQ(Stats.LeftOut, 0u);
  EXPECT_EQ(Stats.Instructions, 50002u);
  ASSERT_EQ(F.Instructions.size(), Stats.Instructions);
  // Each jump and the final mov occupy five bytes. No intermediate
  // instruction may disappear from the navigation map.
  for (size_t I = 0; I < F.Instructions.size(); ++I)
    ASSERT_EQ(F.Instructions[I].first, Image->Entry + 5 * I);
  EXPECT_EQ(F.Instructions.back().first, Image->Entry + File.Text.p_filesz - 1);
  recordProjection(*Image, F.Text);
  EXPECT_NE(F.Text.find("return 7;"), std::string::npos)
      << llvm::StringRef(F.Text).take_back(1000).str();
}

} // namespace
