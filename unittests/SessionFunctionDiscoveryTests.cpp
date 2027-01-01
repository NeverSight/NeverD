//===- SessionFunctionDiscoveryTests.cpp - Recovered function extents
//------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ImageFunctions.h"
#include "SessionImpl.h"
#include "SessionTestAccess.h"
#include "gtest/gtest.h"

#include "neverd/debug/DebugInfoDiscovery.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/sdk/NeverDCAPI.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Object/ELFTypes.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>

namespace {
std::string takeString(const char *Text) {
  const std::string Result = Text ? Text : "";
  neverd_free_string(Text);
  return Result;
}

std::string makeNativeELF(bool AArch64, uint64_t Base = 0x400000,
                          std::string_view TrailingCode = {},
                          std::string_view Body = {}) {
  using ELF = llvm::object::ELF64LE;
  using namespace llvm::ELF;
  std::string Code = !Body.empty() ? std::string(Body)
                     : AArch64
                         ? std::string("\xe0\x00\x80\x52\xc0\x03\x5f\xd6", 8)
                         : std::string("\xb8\x07\x00\x00\x00\xc3", 6);
  Code += TrailingCode;
  const size_t CodeOffset = sizeof(ELF::Ehdr) + sizeof(ELF::Phdr);
  std::string Bytes(CodeOffset + Code.size(), '\0');
  ELF::Ehdr Header{};
  std::memcpy(Header.e_ident, ElfMagic, sizeof(ElfMagic) - 1);
  Header.e_ident[EI_CLASS] = ELFCLASS64;
  Header.e_ident[EI_DATA] = ELFDATA2LSB;
  Header.e_ident[EI_VERSION] = EV_CURRENT;
  Header.e_type = ET_EXEC;
  Header.e_machine = AArch64 ? EM_AARCH64 : EM_X86_64;
  Header.e_version = EV_CURRENT;
  Header.e_entry = Base + CodeOffset;
  Header.e_phoff = sizeof(ELF::Ehdr);
  Header.e_ehsize = sizeof(ELF::Ehdr);
  Header.e_phentsize = sizeof(ELF::Phdr);
  Header.e_phnum = 1;
  Header.e_shentsize = sizeof(ELF::Shdr);
  ELF::Phdr Segment{};
  Segment.p_type = PT_LOAD;
  Segment.p_flags = PF_R | PF_X;
  Segment.p_vaddr = Base;
  Segment.p_paddr = Base;
  Segment.p_filesz = Bytes.size();
  Segment.p_memsz = Bytes.size();
  Segment.p_align = 0x1000;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  std::memcpy(Bytes.data() + sizeof(Header), &Segment, sizeof(Segment));
  Bytes.replace(CodeOffset, Code.size(), Code);
  return Bytes;
}

class SessionFunctionDiscovery : public ::testing::Test {
protected:
  neverd_session_t Session = nullptr;
  std::filesystem::path Directory;
  void SetUp() override {
    llvm::SmallString<128> Path;
    ASSERT_FALSE(
        llvm::sys::fs::createUniqueDirectory("neverd-discovery", Path));
    Directory = Path.c_str();
    Session = neverd_session_create();
    ASSERT_NE(Session, nullptr);
  }
  void TearDown() override {
    neverd_session_destroy(Session);
    std::error_code Error;
    std::filesystem::remove_all(Directory, Error);
  }
  std::string write(std::string_view Name, std::string_view Bytes) {
    const auto File = Directory / Name;
    std::ofstream Stream(File, std::ios::binary);
    Stream.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
    return File.string();
  }
};

/// The functions of \p Path as a program without a session lists them.
std::vector<std::pair<neverd::va_t, std::string>>
functionsOfImage(const std::string &Path) {
  auto Image = neverd::loadBinary(Path);
  EXPECT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  if (!Image)
    return {};
  neverd::DebugInfoResult Debug = neverd::loadDebugInfo(Path, *Image);
  EXPECT_EQ(Debug.Error, "");
  neverd::applyDebugInfo(*Image, Debug);
  return neverd::sdk::imageFunctions(*Image,
                                     neverd::sdk::detectsFunctions(*Image)
                                         ? neverd::sdk::detectFunctions(*Image)
                                         : std::nullopt);
}

/// Expects that \p Path lists the same functions with and without a session,
/// which it returns.
std::vector<std::pair<neverd::va_t, std::string>>
expectSessionListsImage(neverd_session_t Session, const std::string &Path) {
  EXPECT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_GE(neverd_session_discover_functions(Session), 0);
  std::vector<std::pair<neverd::va_t, std::string>> Listed;
  for (const auto &Function :
       reinterpret_cast<neverd::sdk::Session *>(Session)->Functions)
    Listed.emplace_back(Function.Entry, Function.Name);
  EXPECT_EQ(functionsOfImage(Path), Listed);
  return Listed;
}

TEST_F(SessionFunctionDiscovery, ImageAloneListsWhatASessionLists) {
  for (const char *Name :
       {"types/fixtures/linux_libc_calls_x64",
        "types/fixtures/linux_libc_calls_x86",
        "types/fixtures/linux_libc_calls_arm",
        "types/fixtures/linux_libc_calls_arm64",
        "types/fixtures/musl_libc_calls_x64",
        "types/fixtures/dwarf_types.clang.o",
        // Its functions are named by a PDB, and by exports.
        "types/fixtures/local_types.exe", "types/fixtures/renames.exe",
        "types/fixtures/user_imports_x86.exe",
        "types/fixtures/uefi_calls_arm64.efi",
        "types/fixtures/darwin_libc_calls_x64",
        "types/fixtures/darwin_libc_calls_arm64",
        "safety/fixtures/elf-profiles/binaries/mips64",
        "safety/fixtures/elf-profiles/binaries/riscv64"}) {
    SCOPED_TRACE(Name);
    EXPECT_FALSE(expectSessionListsImage(
                     Session, std::string(NEVERD_TEST_SOURCE_DIR) + "/" + Name)
                     .empty());
  }
}

TEST_F(SessionFunctionDiscovery, ImageAloneNamesTheProgramMain) {
  // Without its symbol table the program states no name for the function
  // that _start hands its C library's start routine.
  using ELF = llvm::object::ELF64LE;
  auto File =
      llvm::MemoryBuffer::getFile(std::string(NEVERD_TEST_SOURCE_DIR) +
                                  "/types/fixtures/linux_libc_calls_x64");
  ASSERT_TRUE(static_cast<bool>(File));
  std::string Bytes = (*File)->getBuffer().str();
  ELF::Ehdr Header;
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  unsigned Removed = 0;
  for (unsigned I = 0; I != Header.e_shnum; ++I) {
    char *At = Bytes.data() + Header.e_shoff + I * sizeof(ELF::Shdr);
    ELF::Shdr Section;
    std::memcpy(&Section, At, sizeof(Section));
    if (Section.sh_type != llvm::ELF::SHT_SYMTAB)
      continue;
    Section.sh_type = llvm::ELF::SHT_NULL;
    std::memcpy(At, &Section, sizeof(Section));
    ++Removed;
  }
  ASSERT_EQ(Removed, 1u);
  const auto Listed =
      expectSessionListsImage(Session, write("stripped", Bytes));
  EXPECT_NE(llvm::find(Listed, std::make_pair(neverd::va_t{0x1860},
                                              std::string("main"))),
            Listed.end());
}

TEST_F(SessionFunctionDiscovery, LinearListingUsesFirstExactExtentAfterEdits) {
  const auto Path =
      write("aliases.elf", makeNativeELF(false, 0x400000, {},
                                         std::string("\x90\x90\x90\xc3", 4)));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  auto &State = *reinterpret_cast<neverd::sdk::Session *>(Session);
  const auto Check = [&](uint64_t Address, size_t Count) {
    auto Rows =
        llvm::json::parse(takeString(neverd_disasm_json(Session, Address, 4)));
    ASSERT_TRUE(bool(Rows));
    ASSERT_NE(Rows->getAsArray(), nullptr);
    EXPECT_EQ(Rows->getAsArray()->size(), Count);
  };

  State.Functions = {
      {Entry, 1, "first"}, {Entry, 3, "alias"}, {Entry + 2, 1, "next"}};
  State.functionListChanged();
  Check(Entry, 1);
  Check(Entry + 1, 3);
  Check(Entry + 2, 1);
  std::swap(State.Functions.front(), State.Functions.back());
  State.functionListChanged();
  Check(Entry, 3);
  State.Functions[1].Size = 0;
  State.functionListChanged();
  Check(Entry, 4);
}

TEST_F(SessionFunctionDiscovery,
       NativeDiscoveryBeforeAnalysisPublishesRecoveredExtents) {
  for (bool AArch64 : {false, true}) {
    for (bool Lazy : {false, true}) {
      for (neverd_va_t Base : {0x400000ULL, 0xffff800000400000ULL}) {
        SCOPED_TRACE(AArch64);
        SCOPED_TRACE(Lazy);
        SCOPED_TRACE(Base);
        const std::string Path =
            write("discovered.elf", makeNativeELF(AArch64, Base));
        ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
        const auto Entry = neverd_session_entry_addr(Session);
        ASSERT_EQ(neverd_session_discover_functions(Session), 1);
        auto &State = *reinterpret_cast<neverd::sdk::Session *>(Session);
        ASSERT_EQ(State.Functions.size(), 1u);
        EXPECT_EQ(State.Functions.front().LinkageOrigin,
                  neverd::NameOrigin::Synthesized);
        EXPECT_EQ(State.Functions.front().ResolvedOrigin,
                  neverd::NameOrigin::Synthesized);
        ASSERT_EQ(neverd_func_size(Session, 0), 0);
        const auto Name = takeString(neverd_func_name(Session, 0));
        if (Lazy)
          ASSERT_FALSE(takeString(neverd_ir_low(Session, Entry)).empty());
        else
          ASSERT_EQ(neverd_session_analyze(Session), 1);
        EXPECT_EQ(neverd_func_entry(Session, 0), Entry);
        EXPECT_EQ(neverd_func_size(Session, 0), AArch64 ? 8 : 6);
        EXPECT_EQ(takeString(neverd_func_name(Session, 0)), Name);
        EXPECT_EQ(State.Functions.front().LinkageOrigin,
                  neverd::NameOrigin::Synthesized);
        EXPECT_EQ(State.Functions.front().ResolvedOrigin,
                  neverd::NameOrigin::Synthesized);
        ASSERT_FALSE(takeString(neverd_ir_med(Session, Entry)).empty());
        ASSERT_EQ(neverd_session_analyze(Session), 1);
        EXPECT_EQ(neverd_func_size(Session, 0), AArch64 ? 8 : 6);
      }
    }
  }
}

TEST_F(SessionFunctionDiscovery,
       NativeFunctionDisassemblyDefersSourcePreparation) {
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64);
    const auto Path = write("listing.elf", makeNativeELF(AArch64));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const auto Entry = neverd_session_entry_addr(Session);
    const unsigned Options =
        NEVERD_DISASM_FLOW | NEVERD_DISASM_STACK | NEVERD_DISASM_OPERANDS;
    const auto Source = takeString(neverd_decompile(Session, Entry));
    ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
    const auto Prepared =
        takeString(neverd_function_disasm_json(Session, Entry, 0, 16, Options));
    ASSERT_FALSE(Prepared.empty()) << takeString(neverd_last_error(Session));

    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Session);
    EXPECT_EQ(
        takeString(neverd_function_disasm_json(Session, Entry, 0, 16, Options)),
        Prepared);
    EXPECT_TRUE(State.PipeResult.MedIRDeferred);
    EXPECT_TRUE(State.PipeResult.MedFuncs.empty());
    EXPECT_TRUE(State.PipeResult.HighFuncs.empty());
    const auto *Low = State.findLowFunc(Entry);
    ASSERT_NE(Low, nullptr);
    // Source preparation resumes the listing's recovered CFG without
    // changing either the machine rows or the eventual C source.
    EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);
    EXPECT_FALSE(State.PipeResult.MedIRDeferred);
    EXPECT_EQ(State.findLowFunc(Entry), Low);
    EXPECT_EQ(
        takeString(neverd_function_disasm_json(Session, Entry, 0, 16, Options)),
        Prepared);
  }
}

TEST_F(SessionFunctionDiscovery, CallsAtTheEntryAreSweptInStep) {
  // The image's one PT_LOAD maps its headers too, and a sweep from them
  // decodes `00 e8`, the last header byte with the opcode of the entry's
  // first call, as one instruction.  Swept from the entry, every call is
  // read: main calls a, c and d; a calls b; b calls c.
  constexpr char Code[] = "\xe8\x0b\x00\x00\x00"     // main: call a
                          "\xe8\x12\x00\x00\x00"     // call c
                          "\xe8\x13\x00\x00\x00"     // call d
                          "\xc3"                     // ret
                          "\xe8\x01\x00\x00\x00\xc3" // a: call b; ret
                          "\xe8\x01\x00\x00\x00\xc3" // b: call c; ret
                          "\xb8\x07\x00\x00\x00\xc3" // c: mov eax, 7; ret
                          "\xc3";                    // d: ret
  const std::string Path = write(
      "chain.elf", makeNativeELF(false, 0x400000, {},
                                 std::string_view(Code, sizeof(Code) - 1)));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  ASSERT_EQ(neverd_session_discover_functions(Session), 5);
  for (const uint64_t Offset : {0x0, 0x10, 0x16, 0x1c, 0x22})
    EXPECT_GE(neverd_func_find_by_addr(Session, Entry + Offset), 0) << Offset;
}

TEST_F(SessionFunctionDiscovery, ARawImageFindsWhatItsEntryCalls) {
  // An ESP32-C3 app image names its entry and no other function. Its one
  // segment of code holds start, which calls helper:
  //   start:  addi sp, sp, -16; sw ra, 12(sp); li a0, 41; jal ra, helper;
  //           lw ra, 12(sp); addi sp, sp, 16; ret
  //   helper: addi a0, a0, 1; ret
  constexpr uint32_t Start = 0x40380000;
  const uint32_t Words[] = {0xff010113, 0x00112623, 0x02900513,
                            0x010000ef, 0x00c12083, 0x01010113,
                            0x00008067, 0x00150513, 0x00008067};
  const auto Put = [](std::string &Bytes, uint32_t Value) {
    for (unsigned K = 0; K < 4; ++K)
      Bytes.push_back(static_cast<char>(Value >> (8 * K)));
  };
  std::string Code;
  for (uint32_t Word : Words)
    Put(Code, Word);
  std::string Image(24, '\0');
  Image[0] = '\xE9';
  Image[1] = 1;
  Image[12] = 5;
  std::string Entry;
  Put(Entry, Start);
  Image.replace(4, 4, Entry);
  Put(Image, Start);
  Put(Image, static_cast<uint32_t>(Code.size()));
  Image += Code;
  uint8_t Checksum = 0xEF;
  for (char Byte : Code)
    Checksum ^= static_cast<uint8_t>(Byte);
  Image.resize(Image.size() | 15, '\0');
  Image.push_back(static_cast<char>(Checksum));
  const std::string Path = write("app.bin", Image);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_session_discover_functions(Session), 2);
  EXPECT_GE(neverd_func_find_by_addr(Session, Start), 0);
  EXPECT_GE(neverd_func_find_by_addr(Session, Start + 28), 0);
}

TEST_F(SessionFunctionDiscovery, ExtendingTheListMatchesARebuild) {
  using namespace neverd;
  const std::string EntryCode("\xe8\x01\x00\x00\x00\xc3", 6);
  const std::string CalleeCode("\xb8\x07\x00\x00\x00\xc3", 6);
  const auto Path = write(
      "extend.elf", makeNativeELF(false, 0x400000, CalleeCode, EntryCode));
  for (bool Async : {false, true}) {
    SCOPED_TRACE(Async);
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    auto &State = *sdk::toSession(Session);
    const va_t Entry = neverd_session_entry_addr(Session);
    Symbol Stated = Symbol::makeFunc(Entry, EntryCode.size());
    Stated.Name = "entry_symbol";
    Stated.Origin = NameOrigin::Stated;
    State.Img.Symbols.push_back(std::move(Stated));
    State.Renames[Entry] = "analyst_entry";
    sdk::SessionTestAccess::resetFunctions(State);
    ASSERT_TRUE(State.functionListCurrent());
    ASSERT_EQ(State.Functions.size(), 1u);
    const auto Original = State.Functions.front();
    EXPECT_EQ(Original.LinkageName, "entry_symbol");
    EXPECT_EQ(Original.Name, "analyst_entry");
    EXPECT_EQ(Original.Size, EntryCode.size());

    if (Async) {
      ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
      ASSERT_TRUE(State.FunctionDiscovery);
      State.FunctionDiscovery->Result.wait();
      ASSERT_EQ(neverd_session_discover_functions_step(Session), 1);
    } else {
      ASSERT_EQ(neverd_session_discover_functions(Session), 2);
    }
    ASSERT_TRUE(State.functionListCurrent());
    ASSERT_EQ(State.Functions.size(), 2u);
    EXPECT_EQ(State.Functions.front(), Original);
    EXPECT_EQ(State.Functions.back().Entry, Entry + EntryCode.size());
    const auto Extended = State.Functions;
    const auto OriginalNames = State.OriginalNames;
    sdk::SessionTestAccess::resetFunctions(State);
    EXPECT_EQ(State.Functions, Extended);
    EXPECT_EQ(State.OriginalNames, OriginalNames);
  }
}

TEST_F(SessionFunctionDiscovery, SourcePagesBoundThePageNotTheFunction) {
  const auto Path = write("source-pages.elf", makeNativeELF(true));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  ASSERT_FALSE(
      takeString(neverd_ir_view_json(Session, Entry, "c", 0, 2048)).empty());
  auto &State = *neverd::sdk::toSession(Session);
  auto *Kept = State.findFunctionSource(
      Entry, neverd::sdk::Session::SourceRoute::ImageViewC);
  ASSERT_NE(Kept, nullptr);
  ASSERT_TRUE(Kept->Map);
  ASSERT_FALSE(Kept->Map->Anchors.empty());
  const auto Occurrences = Kept->Map->Anchors.front().Occurrences;
  ASSERT_FALSE(Occurrences.empty());

  // The cached rendering exceeds one adapter response. Multi-byte UTF-8 and
  // a byte-limited page boundary must keep their absolute source coordinates.
  std::string Line = "// \xe8\xa1\x8c";
  Line.resize(8191, 'x');
  Line += '\n';
  constexpr size_t Lines = 4097;
  Kept->Text.clear();
  for (size_t I = 0; I < Lines; ++I)
    Kept->Text += Line;
  ASSERT_GT(Kept->Text.size(), 32u * 1024 * 1024);
  Kept->Map->Anchors = {{Entry, {0, Kept->Text.size()}, Occurrences}};
  Kept->Map->Regions.clear();
  Kept->Map->Definitions.clear();
  Kept->View.reset();

  size_t Offset = 0;
  do {
    const auto Raw =
        takeString(neverd_ir_view_json(Session, Entry, "c", Offset, 2048));
    ASSERT_FALSE(Raw.empty()) << takeString(neverd_last_error(Session));
    ASSERT_LE(Raw.size(), 32u * 1024 * 1024);
    auto Parsed = llvm::json::parse(Raw);
    ASSERT_TRUE(bool(Parsed));
    const auto *Page = Parsed->getAsObject();
    ASSERT_NE(Page, nullptr);
    const auto Text = Page->getString("text");
    ASSERT_TRUE(Text);
    ASSERT_LE(Text->size(), 2u * 1024 * 1024);
    EXPECT_EQ(
        *Text,
        llvm::StringRef(Kept->Text).substr(Offset * Line.size(), Text->size()));
    EXPECT_EQ(Page->getInteger("byte_offset"), Offset * Line.size());
    EXPECT_EQ(Page->getInteger("total_lines"), Lines);
    const auto *Rows = Page->getArray("rows");
    ASSERT_NE(Rows, nullptr);
    ASSERT_GT(Rows->size(), 0u);
    EXPECT_EQ(Rows->size() * Line.size(), Text->size());
    for (size_t I = 0; I < Rows->size(); ++I) {
      const auto *Row = (*Rows)[I].getAsObject();
      ASSERT_NE(Row, nullptr);
      EXPECT_EQ(Row->getInteger("line"), Offset + I);
      EXPECT_EQ(Row->getString("mapping_status"), "instruction_anchor");
      const auto *Addresses = Row->getArray("addresses");
      ASSERT_NE(Addresses, nullptr);
      ASSERT_FALSE(Addresses->empty());
      EXPECT_EQ(Addresses->front().getAsString(),
                neverd::sdk::vaHex(Occurrences.front().Address));
    }
    Offset += Rows->size();
    if (Page->getBoolean("complete").value_or(false))
      break;
    EXPECT_EQ(Page->getInteger("next_offset"), Offset);
  } while (Offset < Lines);
  EXPECT_EQ(Offset, Lines);

  Kept->Text.assign(2u * 1024 * 1024 + 1, 'x');
  Kept->Map->Anchors.clear();
  Kept->View.reset();
  EXPECT_EQ(neverd_ir_view_json(Session, Entry, "c", 0, 2048), nullptr);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("source line"),
            std::string::npos);
  Kept->Text = "\xff\n";
  Kept->View.reset();
  EXPECT_EQ(neverd_ir_view_json(Session, Entry, "c", 0, 2048), nullptr);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("UTF-8"),
            std::string::npos);
}

TEST_F(SessionFunctionDiscovery,
       ComparisonSharesKnownImportTerminationForSizedAndUnsizedBodies) {
  for (bool Indirect : {false, true}) {
    for (bool Sized : {false, true}) {
      for (bool Returning : {false, true}) {
        SCOPED_TRACE(Indirect);
        SCOPED_TRACE(Sized);
        SCOPED_TRACE(Returning);
        std::string Code(0x40, '\xcc');
        // A sole call ends this function's declared body. The bytes beyond
        // it are deliberately not a return, so a missing contract stays
        // incomplete instead of borrowing a layout-based no-return guess.
        const std::string Call =
            Indirect ? std::string("\xff\x15\x1a\x00\x00\x00", 6)
                     : std::string("\xe8\x1b\x00\x00\x00", 5);
        Code.replace(0, Call.size(), Call);
        const auto Path = write("call-termination.elf",
                                makeNativeELF(false, 0x400000, {}, Code));
        ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
        auto &State = *reinterpret_cast<neverd::sdk::Session *>(Session);
        const auto Entry = neverd_session_entry_addr(Session);
        neverd::Import Import;
        Import.Name = Returning ? "ordinary_call" : "__stack_chk_fail";
        Import.IATAddr = Entry + 0x20;
        State.Img.Imports = {Import};
        State.Img.Symbols = {
            neverd::Symbol::makeFunc(Entry, Sized ? Call.size() : 0)};
        neverd::sdk::SessionTestAccess::resetFunctions(State);
        const auto C = neverd_comparison_create();
        const auto Destroy =
            llvm::make_scope_exit([&] { neverd_comparison_destroy(C); });
        ASSERT_EQ(neverd_comparison_run(C, Session, Session,
                                        R"({"discover":false})", nullptr,
                                        nullptr),
                  1)
            << takeString(neverd_comparison_last_error(C));
        const auto Text = takeString(neverd_comparison_graph_json(
            C, ("{\"side\":\"primary\",\"address\":\"0x" +
                llvm::utohexstr(Entry) + "\"}")
                   .c_str()));
        auto Graph = llvm::json::parse(Text);
        ASSERT_TRUE(bool(Graph)) << Text;
        EXPECT_EQ(Graph->getAsObject()->getBoolean("analysis_complete"),
                  !Returning)
            << Text;
        if (!Returning) {
          EXPECT_TRUE(Graph->getAsObject()->getArray("edges")->empty());
          ASSERT_EQ(Graph->getAsObject()->getArray("nodes")->size(), 1u);
          EXPECT_EQ(Graph->getAsObject()
                        ->getArray("nodes")
                        ->front()
                        .getAsObject()
                        ->getInteger("insn_count"),
                    1);
        }
      }
    }
  }
}

TEST_F(SessionFunctionDiscovery, AddressedAssemblyKeepsOneCompleteNativeBody) {
  using namespace neverd;
  constexpr char Body[] = "\xf3\x0f\x1e\xfa\x50" // endbr64; push rax
                          "\x48\xb8\xcd\xcc\xcc\xcc\xcc\xcc\xcc\xcc"
                          "\x48\xf7\xe2"     // mul rdx
                          "\x48\x83\xe0\x07" // and rax,7
                          "\x58\xc3";        // pop rax; ret
  std::string Code(512, '\xcc');
  Code.replace(0, sizeof(Body) - 1, Body, sizeof(Body) - 1);
  constexpr char Namer[] = "\x48\x8d\x05\xf9\xfe\xff\xff\xc3";
  Code.replace(0x100, sizeof(Namer) - 1, Namer, sizeof(Namer) - 1);
  auto Bytes = makeNativeELF(false, 0x400000, {}, Code);
  llvm::object::ELF64LE::Ehdr Header;
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  const uint64_t Target = Header.e_entry;
  Header.e_entry = Target + 0x100;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  const auto Path = write("addressed-assembly.elf", Bytes);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *static_cast<sdk::Session *>(Session);
  auto Guess = Symbol::makeFunc(Target + 18);
  Guess.IsBoundaryGuess = true;
  State.Img.Symbols.push_back(Guess);
  ASSERT_EQ(neverd_session_discover_functions(Session), 2);
  const int Index = neverd_func_find_by_addr(Session, Target);
  ASSERT_GE(Index, 0);
  EXPECT_EQ(neverd_func_entry(Session, Index), Target);
  for (int I = 0; I < neverd_func_count(Session); ++I)
    EXPECT_TRUE(neverd_func_entry(Session, I) == Target ||
                neverd_func_entry(Session, I) == Target + 0x100);
  ASSERT_FALSE(takeString(neverd_ir_low(Session, Target)).empty());
  EXPECT_EQ(neverd_func_size(Session, Index), sizeof(Body) - 1);
  EXPECT_EQ(neverd_session_discover_functions(Session), 2);

  const auto Comparison = neverd_comparison_create();
  ASSERT_TRUE(Comparison);
  auto DestroyComparison =
      llvm::scope_exit([&] { neverd_comparison_destroy(Comparison); });
  EXPECT_EQ(neverd_comparison_run(Comparison, Session, Session,
                                  R"({"discover":true})", nullptr, nullptr),
            1)
      << takeString(neverd_comparison_last_error(Comparison));
  auto Result =
      llvm::json::parse(takeString(neverd_comparison_export_json(Comparison)));
  ASSERT_TRUE(static_cast<bool>(Result)) << llvm::toString(Result.takeError());
  const auto *Matches = Result->getAsObject()->getArray("matches");
  ASSERT_TRUE(Matches);
  EXPECT_EQ(Matches->size(), 2u);
  for (const auto &Match : *Matches)
    EXPECT_EQ(Match.getAsObject()->getBoolean("analysis_complete"), true);
}

TEST_F(SessionFunctionDiscovery, KernelNamesSurviveRenameAndRelisting) {
  using namespace neverd;
  constexpr char Body[] = "\xe0\x00\x80\x52\xc0\x03\x5f\xd6";
  const auto Path =
      write("kernel-entries.elf",
            makeNativeELF(true, 0xffff800000400000ULL, {},
                          std::string_view(Body, sizeof(Body) - 1)));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *static_cast<sdk::Session *>(Session);
  const va_t Entry = neverd_session_entry_addr(Session);
  State.Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const std::string Name = "registered_kernel_callback";
  auto Function = Symbol::makeFunc(Entry);
  Function.Size = 8;
  Function.Name = Name;
  Function.Origin = NameOrigin::Stated;
  State.Img.Symbols.push_back(std::move(Function));
  sdk::SessionTestAccess::resetFunctions(State);
  ASSERT_EQ(State.Functions.size(), 1u);
  ASSERT_EQ(State.Functions.front().LinkageName, Name);
  const auto Check = [&] {
    EXPECT_EQ(takeString(neverd_rename_original(Session, Entry)), Name);
    EXPECT_TRUE(takeString(neverd_rename_original(Session, Entry + 4)).empty());
    EXPECT_EQ(State.OriginalNames.count(Entry), 0u);
  };
  Check();
  ASSERT_EQ(neverd_rename_take(Session, Entry, "selected"), 0);
  EXPECT_EQ(State.Functions.front().Name, "selected");
  Check();
  sdk::SessionTestAccess::resetFunctions(State);
  Check();
  auto Renames = llvm::json::parse(takeString(neverd_renames_json(Session)));
  ASSERT_TRUE(Renames && Renames->getAsArray());
  ASSERT_EQ(Renames->getAsArray()->size(), 1u);
  const auto *Row = Renames->getAsArray()->front().getAsObject();
  ASSERT_TRUE(Row);
  EXPECT_EQ(Row->getString("original"), llvm::StringRef(Name));
  ASSERT_EQ(neverd_rename_take(Session, Entry, nullptr), 0);
  EXPECT_EQ(State.Functions.front().Name, Name);
  Check();

  // When the row disappears its linkage name can no longer supply
  // edit queries. Relisting it should release the separate copy again.
  State.FunctionEdits[Entry] = false;
  sdk::SessionTestAccess::resetFunctions(State);
  ASSERT_TRUE(State.Functions.empty());
  EXPECT_EQ(State.OriginalNames.count(Entry), 1u);
  EXPECT_EQ(takeString(neverd_rename_original(Session, Entry)), Name);
  State.FunctionEdits.erase(Entry);
  sdk::SessionTestAccess::resetFunctions(State);
  ASSERT_EQ(State.Functions.size(), 1u);
  Check();

  auto Alias = Symbol::makeFunc(Entry);
  Alias.Size = 8;
  Alias.Name = "alternative_callback";
  Alias.Origin = NameOrigin::Stated;
  State.Img.Symbols.push_back(std::move(Alias));
  sdk::SessionTestAccess::resetFunctions(State);
  ASSERT_EQ(State.Functions.size(), 2u);
  ASSERT_NE(State.Functions.front().LinkageName,
            State.Functions.back().LinkageName);
  EXPECT_EQ(takeString(neverd_rename_original(Session, Entry)),
            State.Functions.back().LinkageName);
  EXPECT_EQ(State.OriginalNames.count(Entry), 1u);
  ASSERT_EQ(neverd_rename_take(Session, Entry, "selected"), 0);
  EXPECT_EQ(takeString(neverd_rename_original(Session, Entry)),
            State.Functions.back().LinkageName);
}

TEST_F(SessionFunctionDiscovery, KernelDiscoveryPreservesCalledLoaderEntries) {
  using namespace neverd;
  // BL to each leaf, RET, then two MOV/RET leaves.
  constexpr char Body[] = "\x03\x00\x00\x94\x04\x00\x00\x94\xc0\x03\x5f\xd6"
                          "\xe0\x00\x80\x52\xc0\x03\x5f\xd6"
                          "\x20\x00\x80\x52\xc0\x03\x5f\xd6";
  for (bool Async : {false, true}) {
    SCOPED_TRACE(Async);
    const auto Path =
        write("called-guess-a64.elf",
              makeNativeELF(true, 0xffff800000400000ULL, {},
                            std::string_view(Body, sizeof(Body) - 1)));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    auto &State = *static_cast<sdk::Session *>(Session);
    const va_t Entry = neverd_session_entry_addr(Session);
    State.Img.AArch64LinuxKernel =
        std::make_shared<AArch64LinuxKernelMetadata>();
    auto Guess = Symbol::makeFunc(Entry + 12);
    Guess.IsBoundaryGuess = true;
    Guess.Size = 8;
    State.Img.Symbols.push_back(Guess);
    sdk::SessionTestAccess::resetFunctions(State);
    ASSERT_TRUE(State.functionListCurrent());
    if (Async) {
      ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
      ASSERT_TRUE(State.FunctionDiscovery);
      State.FunctionDiscovery->Result.wait();
      ASSERT_EQ(neverd_session_discover_functions_step(Session), 1);
    } else {
      ASSERT_EQ(neverd_session_discover_functions(Session), 3);
    }
    ASSERT_EQ(State.Functions.size(), 3u);
    EXPECT_EQ(State.Functions[1].Entry, Entry + 12);
    EXPECT_EQ(State.Functions[1].Size, 8u);
    EXPECT_EQ(State.Functions[2].Entry, Entry + 20);
    const auto Listed = State.Functions;
    const auto Originals = State.OriginalNames;
    sdk::SessionTestAccess::resetFunctions(State);
    EXPECT_EQ(Listed, State.Functions);
    EXPECT_EQ(Originals, State.OriginalNames);
  }
}

TEST_F(SessionFunctionDiscovery, DiscoveryTellsTheImageACalledGuessIsNone) {
  using namespace neverd;
  // `mov eax,7; int3`, then a start only a prologue guess names, which a
  // call further on reaches.  Discovery, in steps or at once, tells the
  // session's image that code names it, so it is no guess there.
  constexpr char Body[] = "\xb8\x07\x00\x00\x00\xcc"  // mov eax,7; int3
                          "\xb8\x2a\x00\x00\x00\xc3"  // mov eax,42; ret
                          "\xe8\xf5\xff\xff\xff\xc3"; // call +6; ret
  for (bool Async : {false, true}) {
    SCOPED_TRACE(Async);
    const auto Path =
        write("called-guess.elf",
              makeNativeELF(false, 0x400000, {},
                            std::string_view(Body, sizeof(Body) - 1)));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    auto &State = *static_cast<sdk::Session *>(Session);
    const va_t Guessed = neverd_session_entry_addr(Session) + 6;
    auto Guess = Symbol::makeFunc(Guessed);
    Guess.IsBoundaryGuess = true;
    State.Img.Symbols.push_back(Guess);
    sdk::SessionTestAccess::resetFunctions(State);
    ASSERT_EQ(State.Img.boundaryGuessFunctionStarts().count(Guessed), 1u);
    if (Async) {
      ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
      ASSERT_TRUE(State.FunctionDiscovery);
      State.FunctionDiscovery->Result.wait();
      ASSERT_EQ(neverd_session_discover_functions_step(Session), 1);
    } else {
      ASSERT_GE(neverd_session_discover_functions(Session), 0);
    }
    EXPECT_EQ(State.Img.boundaryGuessFunctionStarts().count(Guessed), 0u);
    EXPECT_GE(neverd_func_find_by_addr(Session, Guessed), 0);
  }
}

TEST_F(SessionFunctionDiscovery,
       CompletedDiscoveryRefutesOnlyUnconfirmedLoaderGuesses) {
  using namespace neverd;
  for (bool Async : {false, true}) {
    SCOPED_TRACE(Async);
    // Bytes beyond the entry are invalid instruction starts. Only the
    // provisional guess must disappear; stated and user-owned entries stay
    // available for inspection even when their bodies cannot be decoded, as
    // does a guess that debug information names, which renames it in place.
    const auto Path = write(
        "guesses.elf", makeNativeELF(false, 0x400000, std::string(64, '\x06')));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    auto &State = *static_cast<sdk::Session *>(Session);
    const va_t Entry = neverd_session_entry_addr(Session);
    const va_t Rejected = Entry + 8, Stated = Entry + 16, Renamed = Entry + 24,
               Created = Entry + 32, DebugNamed = Entry + 40;
    for (va_t Address : {Rejected, Stated, Renamed, Created, DebugNamed}) {
      Symbol Symbol = Symbol::makeFunc(Address);
      Symbol.IsBoundaryGuess = Address != Stated;
      if (Address == DebugNamed) {
        Symbol.Name = "named_by_debug_info";
        Symbol.Origin = NameOrigin::Stated;
      }
      State.Img.Symbols.push_back(Symbol);
    }
    State.Renames[Renamed] = "analyst_name";
    State.FunctionEdits[Created] = true;
    sdk::SessionTestAccess::resetFunctions(State);
    ASSERT_GE(neverd_func_find_by_addr(Session, Rejected), 0);
    if (Async) {
      ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
      ASSERT_TRUE(State.FunctionDiscovery);
      State.FunctionDiscovery->Result.wait();
      ASSERT_EQ(neverd_session_discover_functions_step(Session), 1);
    } else {
      ASSERT_GE(neverd_session_discover_functions(Session), 0);
    }
    ASSERT_TRUE(State.DiscoveredFunctions);
    EXPECT_FALSE(llvm::any_of(*State.DiscoveredFunctions, [&](const auto &F) {
      return F.first == Rejected;
    }));
    for (bool Rebuild : {false, true}) {
      if (Rebuild)
        sdk::SessionTestAccess::resetFunctions(State);
      EXPECT_EQ(neverd_func_find_by_addr(Session, Rejected), -1);
      for (va_t Kept : {Entry, Stated, Renamed, Created, DebugNamed})
        EXPECT_GE(neverd_func_find_by_addr(Session, Kept), 0) << Kept;
      EXPECT_EQ(takeString(neverd_func_name(
                    Session, neverd_func_find_by_addr(Session, Renamed))),
                "analyst_name");
    }
    // The symbol remains diagnostic evidence in the image, not a mutated
    // loader fact. Creating it explicitly restores the user-owned function.
    EXPECT_TRUE(llvm::any_of(State.Img.Symbols, [&](const Symbol &Symbol) {
      return Symbol.Addr == Rejected && Symbol.IsBoundaryGuess;
    }));
    ASSERT_EQ(neverd_func_create(Session, Rejected), 0);
    EXPECT_GE(neverd_func_find_by_addr(Session, Rejected), 0);
  }
}

TEST_F(SessionFunctionDiscovery,
       RecoveredExtentsSurviveSelectingAnotherFunction) {
  // An x86-64 entry that calls the function after it: discovery lists both
  // without extents, and each complete lift gives its function one.
  // Selecting the second keeps the first's, and the list read from the
  // image stays the one a rebuild would make.
  const std::string EntryCode("\xe8\x01\x00\x00\x00\xc3", 6);
  const std::string CalleeCode("\xb8\x07\x00\x00\x00\xc3", 6);
  const std::string Path =
      write("calls.elf", makeNativeELF(false, 0x400000, CalleeCode, EntryCode));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Callee = Entry + EntryCode.size();
  ASSERT_EQ(neverd_session_discover_functions(Session), 2);
  const int EntryIndex = neverd_func_find_by_addr(Session, Entry);
  const int CalleeIndex = neverd_func_find_by_addr(Session, Callee);
  ASSERT_GE(EntryIndex, 0);
  ASSERT_GE(CalleeIndex, 0);
  EXPECT_EQ(neverd_func_size(Session, EntryIndex), 0);
  EXPECT_EQ(neverd_func_size(Session, CalleeIndex), 0);

  // As warming leaves a session: its analysis reads the current signature
  // features, so each view prepared selects its function rather than
  // starting the analysis over.
  auto &State = *reinterpret_cast<neverd::sdk::Session *>(Session);
  State.PipelineFeatureGeneration = State.SigDB.featureGeneration();
  ASSERT_EQ(neverd_prepare_function_view(Session, Entry, "low"), 1);
  EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Entry});
  EXPECT_EQ(neverd_func_size(Session, EntryIndex), 6);
  ASSERT_EQ(neverd_prepare_function_view(Session, Callee, "low"), 1);
  EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Callee});
  EXPECT_EQ(neverd_func_find_by_addr(Session, Entry), EntryIndex);
  EXPECT_EQ(neverd_func_size(Session, CalleeIndex), 6);
  EXPECT_EQ(neverd_func_size(Session, EntryIndex), 6);
  EXPECT_TRUE(State.functionListCurrent());

  // A rebuild from the image keeps them too.
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  EXPECT_EQ(neverd_func_size(Session, EntryIndex), 6);
  EXPECT_EQ(neverd_func_size(Session, CalleeIndex), 6);
}

TEST_F(SessionFunctionDiscovery,
       NativeRecoveryKeepsKnownExtentsAndDeletedEntries) {
  for (bool MissingEntry : {false, true}) {
    auto &State = *reinterpret_cast<neverd::sdk::Session *>(Session);
    State.Loaded = true;
    State.Img.Arch = neverd::Arch::X64;
    State.PipeRan = true;
    State.PipeResult.Success = true;
    State.NativeFunctionsSynchronized = false;
    State.Functions = {{0x1000, 0, "discovered"}, {0x2000, 23, "stated"}};
    State.functionListChanged();
    State.FunctionEdits[0x4000] = false;
    State.PipeResult.LowFuncs.clear();
    for (auto Entry : {0x1000, 0x2000, 0x4000}) {
      neverd::LowFunc F;
      F.Entry = Entry;
      F.OriginalSize = 8;
      State.PipeResult.LowFuncs.push_back(std::move(F));
    }
    if (MissingEntry) {
      neverd::LowFunc F;
      F.Entry = 0x3000;
      F.OriginalSize = 12;
      State.PipeResult.LowFuncs.push_back(std::move(F));
    }
    ASSERT_EQ(neverd_func_count(Session), MissingEntry ? 3 : 2);
    EXPECT_EQ(neverd_func_size(Session, 0), 8);
    EXPECT_EQ(neverd_func_size(Session, 1), 23);
    EXPECT_EQ(neverd_func_find_by_addr(Session, 0x4000), -1);
    if (MissingEntry)
      EXPECT_EQ(neverd_func_size(Session, 2), 12);
  }
}

TEST_F(SessionFunctionDiscovery, CooperativeStopKeepsInventoryAndAllowsRetry) {
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64);
    const std::string Padding(1024 * 1024, AArch64 ? '\0' : '\x90');
    const auto Path =
        write("cancel.elf", makeNativeELF(AArch64, 0x400000, Padding));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    auto &State = *static_cast<neverd::sdk::Session *>(Session);
    const auto Count = neverd_func_count(Session);
    const auto Revision = State.FunctionListRevision;
    const auto Verified = State.Img.VerifiedFunctionEntries;
    std::atomic<unsigned> Probes{0};
    const auto Cancel = [](void *Context) -> int {
      return static_cast<std::atomic<unsigned> *>(Context)->fetch_add(1) >= 64;
    };
    EXPECT_EQ(
        neverd_session_discover_functions_cancellable(Session, Cancel, &Probes),
        -2);
    EXPECT_GT(Probes.load(), 64u);
    EXPECT_FALSE(State.DiscoveredFunctions);
    EXPECT_FALSE(State.FunctionDiscovery);
    EXPECT_EQ(State.FunctionListRevision, Revision);
    EXPECT_EQ(State.Img.VerifiedFunctionEntries, Verified);
    EXPECT_EQ(neverd_func_count(Session), Count);
    EXPECT_NE(takeString(neverd_last_error(Session)).find("cancelled"),
              std::string::npos);
    std::unique_ptr<void, decltype(&neverd_session_destroy)> Fresh(
        neverd_session_create(), neverd_session_destroy);
    ASSERT_EQ(neverd_session_load(Fresh.get(), Path.c_str()), 1);
    const auto Complete = neverd_session_discover_functions(Fresh.get());
    ASSERT_GE(Complete, 0);
    ASSERT_EQ(neverd_session_discover_functions(Session), Complete);
    const auto &Expected = *static_cast<neverd::sdk::Session *>(Fresh.get());
    EXPECT_EQ(State.Functions, Expected.Functions);
    EXPECT_EQ(State.Img.VerifiedFunctionEntries,
              Expected.Img.VerifiedFunctionEntries);
    EXPECT_TRUE(State.DiscoveredFunctions);
    EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
  }
}

TEST_F(SessionFunctionDiscovery,
       CooperativeStopJoinsPendingSnapshotBeforeRetry) {
  const auto Path =
      write("pending.elf",
            makeNativeELF(false, 0x400000, std::string(1024 * 1024, '\x90')));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Count = neverd_func_count(Session);
  auto &State = *static_cast<neverd::sdk::Session *>(Session);
  ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
  ASSERT_TRUE(State.FunctionDiscovery);
  const auto Token = State.FunctionDiscovery->Cancel;
  const auto Revision = State.FunctionListRevision;
  EXPECT_EQ(neverd_session_discover_functions_cancellable(
                Session, [](void *) { return 1; }, nullptr),
            -2);
  EXPECT_TRUE(Token->load());
  EXPECT_FALSE(State.FunctionDiscovery);
  EXPECT_FALSE(State.DiscoveredFunctions);
  EXPECT_EQ(State.FunctionListRevision, Revision);
  EXPECT_EQ(neverd_func_count(Session), Count);
  std::unique_ptr<void, decltype(&neverd_session_destroy)> Fresh(
      neverd_session_create(), neverd_session_destroy);
  ASSERT_EQ(neverd_session_load(Fresh.get(), Path.c_str()), 1);
  const auto Complete = neverd_session_discover_functions(Fresh.get());
  ASSERT_GE(Complete, 0);
  ASSERT_EQ(neverd_session_discover_functions(Session), Complete);
  const auto &Expected = *static_cast<neverd::sdk::Session *>(Fresh.get());
  EXPECT_EQ(State.Functions, Expected.Functions);
  EXPECT_EQ(State.Img.VerifiedFunctionEntries,
            Expected.Img.VerifiedFunctionEntries);
  EXPECT_TRUE(State.DiscoveredFunctions);
}

TEST_F(SessionFunctionDiscovery, ClosingSessionStopsItsOwnedDiscovery) {
  const auto Path =
      write("closing.elf",
            makeNativeELF(false, 0x400000, std::string(1024 * 1024, '\x90')));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
  auto &State = *static_cast<neverd::sdk::Session *>(Session);
  ASSERT_TRUE(State.FunctionDiscovery);
  const auto Token = State.FunctionDiscovery->Cancel;
  neverd_session_destroy(Session);
  Session = nullptr;
  EXPECT_TRUE(Token->load());
}

TEST_F(SessionFunctionDiscovery,
       NonNativeSynchronousQueryDoesNotJoinAnEarlierJob) {
  const auto Native = write("earlier.elf", makeNativeELF(false));
  const auto Contract = write("current.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Native.c_str()), 1);
  auto &State = *static_cast<neverd::sdk::Session *>(Session);
  std::promise<neverd::sdk::Session::FunctionDiscoveryResult> Pending;
  State.FunctionDiscovery.emplace(neverd::sdk::Session::FunctionDiscoveryJob{
      State.FunctionListRevision, Pending.get_future()});
  ASSERT_EQ(neverd_session_load(Session, Contract.c_str()), 1);
  ASSERT_TRUE(State.FunctionDiscovery);
  // A query for the replacement input must not wait for an unrelated job.
  // It requests retirement, then a later poll drains the completed future.
  EXPECT_TRUE(State.FunctionDiscovery->Cancel->load());
  EXPECT_GE(neverd_session_discover_functions(Session), 0);
  EXPECT_TRUE(State.FunctionDiscovery);
  Pending.set_value({});
  EXPECT_EQ(neverd_session_discover_functions_step(Session), 1);
  EXPECT_FALSE(State.FunctionDiscovery);
}

} // namespace
