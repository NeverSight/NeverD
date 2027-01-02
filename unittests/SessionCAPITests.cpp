//===- SessionCAPITests.cpp - public session failure contracts ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Verify session C ABI failures, analysis results and source contracts.
///
//===----------------------------------------------------------------------===//

#include "FastSessionLoad.h"
#include "FastView.h"
#include "InstructionFlow.h"
#include "LLVMFunctionView.h"
#include "NativeMobileSession.h"
#include "SessionImpl.h"
#include "SessionTestAccess.h"

#include "neverd/Limits.h"
#include "neverd/fast/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFException.h"
#include "neverd/sdk/Limits.h"
#include "neverd/sdk/NeverDCAPI.h"
#include "neverd/support/ProjectWriteLock.h"
#include "neverd/types/HeaderLibrary.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/ArchiveWriter.h"
#include "llvm/Object/ELFTypes.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#ifndef _WIN32
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#ifndef NEVERD_RUNTIME_FIXTURE_COMPILER
#define NEVERD_RUNTIME_FIXTURE_COMPILER ""
#endif

namespace neverd {
class PipelineTestPeer {
public:
  static std::shared_ptr<const void>
  analysisFacts(const PipelineAnalysisCache &Cache) {
    return Cache.Facts;
  }
  static const OmittedCalleeMemo *
  calleeSignatures(const PipelineAnalysisCache &Cache) {
    return Cache.CalleeSignatures.get();
  }
  static size_t retentionLimit(const PipelineAnalysisCache &Cache) {
    return Cache.RetentionLimit;
  }
};
} // namespace neverd

namespace {

// Windows headers retain long's source identity when the host has the same
// width, with exact-width fallback on LP64. These are declaration expectations,
// independent of the renderer used by the public source views.
constexpr char WindowsLongC[] =
    "__typeof__(__builtin_choose_expr(sizeof(long) == 4, (long)0, (int32_t)0))";
constexpr char WindowsUnsignedLongC[] =
    "__typeof__(__builtin_choose_expr(sizeof(unsigned long) == 4, "
    "(unsigned long)0, (uint32_t)0))";

TEST(SessionInterpreterRecovery, RejectsTruncatedOptionsBeforeReadingFields) {
  neverd_session_t Session = neverd_session_create();
  ASSERT_NE(Session, nullptr);
  // Only the size field is accessible through this versioned options prefix.
  size_t SizeOnly = sizeof(size_t);
  const char *Report = nullptr;
  const char *Source = neverd_devirtualize_source_v1(
      Session, 0,
      reinterpret_cast<const neverd_devirtualize_options_v1 *>(&SizeOnly),
      &Report);
  EXPECT_EQ(Source, nullptr);
  ASSERT_NE(Report, nullptr);
  auto Parsed = llvm::json::parse(Report);
  ASSERT_TRUE(static_cast<bool>(Parsed));
  ASSERT_NE(Parsed->getAsObject(), nullptr);
  EXPECT_EQ(Parsed->getAsObject()->getBoolean("complete"), false);
  EXPECT_TRUE(Parsed->getAsObject()->getString("error").has_value());
  neverd_free_string(Report);
  neverd_session_destroy(Session);
}

TEST(SessionInterpreterRecovery, RejectsUnknownFlagsWithoutPublishingSource) {
  neverd_session_t Session = neverd_session_create();
  ASSERT_NE(Session, nullptr);
  neverd_devirtualize_options_v1 Options{};
  Options.struct_size = sizeof(Options);
  Options.reserved = 1;
  const char *Report = nullptr;
  EXPECT_EQ(neverd_devirtualize_source_v1(Session, 0, &Options, &Report),
            nullptr);
  ASSERT_NE(Report, nullptr);
  EXPECT_NE(std::string(Report).find("invalid devirtualize flags"),
            std::string::npos);
  neverd_free_string(Report);
  neverd_session_destroy(Session);
}

TEST(SessionInterpreterRecovery, NullSessionClearsTheReportDestination) {
  const char *Report = "previous";
  EXPECT_EQ(neverd_devirtualize_source_v1(nullptr, 0, nullptr, &Report),
            nullptr);
  EXPECT_EQ(Report, nullptr);
}

std::string takeString(const char *Value) {
  if (!Value)
    return {};
  std::string Text(Value);
  neverd_free_string(Value);
  return Text;
}

/// The arguments the first call to \p Callee after \p Caller's name in the
/// C \p Text passes, by their text.
std::vector<std::string> callArguments(llvm::StringRef Text,
                                       llvm::StringRef Caller,
                                       llvm::StringRef Callee) {
  std::vector<std::string> Arguments;
  const std::string Call = (Callee + "(").str();
  size_t At = Text.find((Caller + "(").str());
  while (At != llvm::StringRef::npos) {
    At = Text.find(Call, At + 1);
    if (At == llvm::StringRef::npos ||
        (!llvm::isAlnum(Text[At - 1]) && Text[At - 1] != '_'))
      break;
  }
  if (At == llvm::StringRef::npos)
    return Arguments;
  std::string Argument;
  int Depth = 0;
  for (const char C : Text.drop_front(At + Call.size())) {
    if (Depth == 0 && (C == ',' || C == ')')) {
      const llvm::StringRef Trimmed = llvm::StringRef(Argument).trim();
      if (C == ',' || !Trimmed.empty())
        Arguments.push_back(Trimmed.str());
      Argument.clear();
      if (C == ')')
        break;
      continue;
    }
    Depth += C == '(' ? 1 : C == ')' ? -1 : 0;
    Argument += C;
  }
  return Arguments;
}

TEST(SessionARMFunctionMode, RejectsInvalidModeAndAcceptsObjectAddressZero) {
  EXPECT_EQ(neverd_session_set_arm_function_mode(
                nullptr, 0, NEVERD_ARM_FUNCTION_MODE_THUMB),
            0);
  neverd_session_t Session = neverd_session_create();
  ASSERT_NE(Session, nullptr);
  EXPECT_EQ(neverd_session_set_arm_function_mode(Session, 0, 99), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("ARM function mode"),
            std::string::npos);
  EXPECT_EQ(neverd_session_set_arm_function_mode(
                Session, 0, NEVERD_ARM_FUNCTION_MODE_THUMB),
            1);
  EXPECT_EQ(neverd_session_set_arm_function_mode(
                Session, 0, NEVERD_ARM_FUNCTION_MODE_CLEAR),
            1);
  neverd_session_destroy(Session);
}

// Owned linked Mach-O bytes, not a Swift compiler fixture. The symbol's raw
// bytes make the pre-normalization observer boundary directly observable.
std::string makeObservedMachO(bool AArch64, const std::string &Name) {
  using namespace llvm::MachO;
  constexpr uint64_t Base = 0x100000000ULL;
  constexpr uint32_t CodeOffset = 0x400;
  constexpr uint32_t SymbolsOffset = 0x1000;
  constexpr uint32_t StringsOffset = 0x1010;
  constexpr uint32_t TextCommandSize =
      sizeof(segment_command_64) + sizeof(section_64);
  constexpr uint32_t CommandsSize =
      TextCommandSize + sizeof(segment_command_64) + sizeof(symtab_command) +
      sizeof(entry_point_command);
  static_assert(sizeof(mach_header_64) + CommandsSize < CodeOffset);
  if (Name.empty() || Name.size() > 127 || Name.find('\0') != std::string::npos)
    throw std::invalid_argument("invalid owned Mach-O fixture symbol");
  const std::string Code =
      AArch64 ? std::string("\xe0\x00\x80\x52\xc0\x03\x5f\xd6", 8)
              : std::string("\xb8\x07\x00\x00\x00\xc3", 6);
  std::string Bytes(0x1200, '\0');
  const auto Put = [&Bytes](size_t Offset, const auto &Object) {
    std::memcpy(Bytes.data() + Offset, &Object, sizeof(Object));
  };
  mach_header_64 Header{};
  Header.magic = MH_MAGIC_64;
  Header.cputype = AArch64 ? CPU_TYPE_ARM64 : CPU_TYPE_X86_64;
  Header.cpusubtype = AArch64 ? uint32_t(CPU_SUBTYPE_ARM64_ALL)
                              : uint32_t(CPU_SUBTYPE_X86_64_ALL);
  Header.filetype = MH_EXECUTE;
  Header.ncmds = 4;
  Header.sizeofcmds = CommandsSize;
  Header.flags = MH_NOUNDEFS;
  Put(0, Header);
  size_t Command = sizeof(Header);
  segment_command_64 Segment{};
  Segment.cmd = LC_SEGMENT_64;
  Segment.cmdsize = TextCommandSize;
  std::memcpy(Segment.segname, "__TEXT", 6);
  Segment.vmaddr = Base;
  Segment.vmsize = Segment.filesize = 0x1000;
  Segment.maxprot = Segment.initprot = VM_PROT_READ | VM_PROT_EXECUTE;
  Segment.nsects = 1;
  Put(Command, Segment);
  section_64 Section{};
  std::memcpy(Section.sectname, "__text", 6);
  std::memcpy(Section.segname, "__TEXT", 6);
  Section.addr = Base + CodeOffset;
  Section.size = Code.size();
  Section.offset = CodeOffset;
  Section.align = AArch64 ? 2 : 0;
  Section.flags = static_cast<uint32_t>(S_REGULAR) |
                  static_cast<uint32_t>(S_ATTR_PURE_INSTRUCTIONS);
  Put(Command + sizeof(Segment), Section);
  Command += TextCommandSize;
  Segment = {};
  Segment.cmd = LC_SEGMENT_64;
  Segment.cmdsize = sizeof(Segment);
  std::memcpy(Segment.segname, "__LINKEDIT", 10);
  Segment.vmaddr = Base + SymbolsOffset;
  Segment.fileoff = SymbolsOffset;
  Segment.vmsize = Segment.filesize = 0x200;
  Segment.maxprot = Segment.initprot = VM_PROT_READ;
  Put(Command, Segment);
  Command += sizeof(Segment);
  symtab_command Symbols{};
  Symbols.cmd = LC_SYMTAB;
  Symbols.cmdsize = sizeof(Symbols);
  Symbols.symoff = SymbolsOffset;
  Symbols.nsyms = 1;
  Symbols.stroff = StringsOffset;
  Symbols.strsize = static_cast<uint32_t>(Name.size() + 2);
  Put(Command, Symbols);
  Command += sizeof(Symbols);
  entry_point_command Main{};
  Main.cmd = LC_MAIN;
  Main.cmdsize = sizeof(Main);
  Main.entryoff = CodeOffset;
  Put(Command, Main);
  nlist_64 Symbol{};
  Symbol.n_strx = 1;
  Symbol.n_type = static_cast<uint8_t>(N_SECT) | static_cast<uint8_t>(N_EXT);
  Symbol.n_sect = 1;
  Symbol.n_value = Base + CodeOffset;
  Put(SymbolsOffset, Symbol);
  Bytes.replace(CodeOffset, Code.size(), Code);
  Bytes.replace(StringsOffset + 1, Name.size(), Name);
  return Bytes;
}

struct ObservedMobileImage {
  unsigned Calls = 0;
  neverd::BinaryFormat Format = neverd::BinaryFormat::Unknown;
  neverd::Arch Architecture = neverd::Arch::Unknown;
  std::string Raw;
  std::vector<std::string> Names;

  static void observe(const neverd::BinaryImage &Image, void *Context) {
    auto &Snapshot = *static_cast<ObservedMobileImage *>(Context);
    ++Snapshot.Calls;
    Snapshot.Format = Image.Format;
    Snapshot.Architecture = Image.Arch;
    Snapshot.Raw.assign(reinterpret_cast<const char *>(Image.Raw.data()),
                        Image.Raw.size());
    Snapshot.Names.clear();
    for (const auto &Symbol : Image.Symbols)
      Snapshot.Names.push_back(Symbol.Name);
  }
};

class MobileObserverFailure : public std::runtime_error {
public:
  MobileObserverFailure()
      : std::runtime_error("owned mobile metadata failure") {}
};

class ScopedNativePhaseEnvironment {
public:
  ScopedNativePhaseEnvironment() {
    if (const char *Value = std::getenv("NEVERD_NATIVE_PHASES")) {
      HadValue = true;
      Original = Value;
    }
  }

  ~ScopedNativePhaseEnvironment() {
    EXPECT_EQ(set(HadValue ? Original.c_str() : nullptr), 0);
  }

  int set(const char *Value) const {
#ifdef _WIN32
    return _putenv_s("NEVERD_NATIVE_PHASES", Value ? Value : "");
#else
    return Value ? setenv("NEVERD_NATIVE_PHASES", Value, 1)
                 : unsetenv("NEVERD_NATIVE_PHASES");
#endif
  }

private:
  bool HadValue = false;
  std::string Original;
};

struct CapturedPhaseLoad {
  int Status;
  std::string Diagnostic;
  std::string Error;
};

CapturedPhaseLoad capturePhaseLoad(neverd_session_t Session, const char *Path) {
  testing::internal::CaptureStderr();
  const int Status = neverd_session_load(Session, Path);
  std::string Diagnostic = testing::internal::GetCapturedStderr();
  return {Status, std::move(Diagnostic),
          takeString(neverd_last_error(Session))};
}

void expectSessionPhasePair(const std::string &Diagnostic, const char *Event) {
  llvm::StringRef Remaining(Diagnostic);
  ASSERT_TRUE(Remaining.consume_front(
      "[neverd-child-phase] phase=session_load event=begin iteration=0 "
      "elapsed_ms=0\n"))
      << Diagnostic;
  const std::string End =
      std::string("[neverd-child-phase] phase=session_load event=") + Event +
      " iteration=0 elapsed_ms=";
  ASSERT_TRUE(Remaining.consume_front(End)) << Diagnostic;
  ASSERT_TRUE(Remaining.consume_back("\n")) << Diagnostic;
  ASSERT_FALSE(Remaining.empty());
  EXPECT_TRUE(std::all_of(Remaining.begin(), Remaining.end(), [](char C) {
    return C >= '0' && C <= '9';
  })) << Diagnostic;
  uint64_t Elapsed = 0;
  EXPECT_FALSE(Remaining.getAsInteger(10, Elapsed)) << Diagnostic;
  // The elapsed value has no timing threshold. Exact consumption forbids
  // extra records, path/error disclosure, or a completed/aborted failure.
}

#ifndef _WIN32
int exerciseFailedPhaseSink(neverd_session_t Session, const std::string &Input,
                            const std::string &Missing, bool Full,
                            bool Enabled) {
  if (unsetenv("NEVERD_NATIVE_PHASES") != 0)
    return 10;
  if (neverd_session_load(Session, Input.c_str()) != 1)
    return 11;
  const std::string BeforeError = takeString(neverd_last_error(Session));
  const std::string BeforeHeaders = takeString(neverd_headers_json(Session));
  if (!BeforeError.empty() || BeforeHeaders.empty() || llvm::errs().has_error())
    return 12;
  if (setenv("NEVERD_NATIVE_PHASES", Enabled ? "1" : "0", 1) != 0)
    return 13;
  const int SavedStderr = dup(STDERR_FILENO);
  if (SavedStderr < 0)
    return 14;
  if (Full) {
    const int Sink = open("/dev/full", O_WRONLY);
    if (Sink < 0 || dup2(Sink, STDERR_FILENO) < 0)
      return 15;
    close(Sink);
  } else if (close(STDERR_FILENO) != 0) {
    return 16;
  }
  errno = 0;
  const bool SinkFailed =
      ::write(STDERR_FILENO, "x", 1) == -1 && errno == (Full ? ENOSPC : EBADF);
  const int Loaded = neverd_session_load(Session, Input.c_str());
  const std::string LoadedError = takeString(neverd_last_error(Session));
  const std::string Headers = takeString(neverd_headers_json(Session));
  const int Failed = neverd_session_load(Session, Missing.c_str());
  const std::string Failure = takeString(neverd_last_error(Session));
  const bool PreservedImage =
      neverd_session_is_loaded(Session) == 1 &&
      takeString(neverd_session_file_path(Session)) == Input;
  const int Restored = dup2(SavedStderr, STDERR_FILENO);
  close(SavedStderr);
  if (Restored < 0)
    return 17;
  if (!SinkFailed || Loaded != 1 || LoadedError != BeforeError ||
      Headers != BeforeHeaders || Failed != 0 ||
      Failure != "file not found: " + Missing || !PreservedImage)
    return 18;
  // Do not clear global stream errors: that would hide the v1 regression.
  if (llvm::errs().has_error())
    return 19;
  llvm::errs() << "phase-sink-restored\n";
  llvm::errs().flush();
  return llvm::errs().has_error() ? 20 : 0;
}
#endif

// A sectionless executable with one RX segment and a two-instruction body.
// Keeping both ISAs in the fixture makes decoder state observable on reload.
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

// Give the native function a loader-provided name without passing it through
// another JSON API before the IR page boundary under test.
std::string makeNamedNativeELF(const std::string &Name,
                               uint64_t Base = 0x400000, bool AArch64 = false,
                               std::string_view Body = {}) {
  using ELF = llvm::object::ELF64LE;
  using namespace llvm::ELF;
  std::string Bytes = makeNativeELF(AArch64, Base, {}, Body);
  const auto CodeSize = Bytes.size() - sizeof(ELF::Ehdr) - sizeof(ELF::Phdr);
  ELF::Ehdr Header{};
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  std::array<ELF::Shdr, 5> Sections{};
  Sections[1].sh_name = 1;
  Sections[1].sh_type = SHT_PROGBITS;
  Sections[1].sh_flags = SHF_ALLOC | SHF_EXECINSTR;
  Sections[1].sh_addr = Header.e_entry;
  Sections[1].sh_offset = sizeof(ELF::Ehdr) + sizeof(ELF::Phdr);
  Sections[1].sh_size = CodeSize;
  Sections[1].sh_addralign = AArch64 ? 4 : 1;

  Bytes.resize((Bytes.size() + 7) & ~size_t(7), '\0');
  std::array<ELF::Sym, 2> Symbols{};
  Symbols[1].st_name = 1;
  Symbols[1].setBindingAndType(STB_GLOBAL, STT_FUNC);
  Symbols[1].st_shndx = 1;
  Symbols[1].st_value = Header.e_entry;
  Symbols[1].st_size = CodeSize;
  Sections[2].sh_name = 7;
  Sections[2].sh_type = SHT_SYMTAB;
  Sections[2].sh_offset = Bytes.size();
  Sections[2].sh_size = sizeof(Symbols);
  Sections[2].sh_link = 3;
  Sections[2].sh_info = 1;
  Sections[2].sh_addralign = 8;
  Sections[2].sh_entsize = sizeof(ELF::Sym);
  Bytes.append(reinterpret_cast<const char *>(Symbols.data()), sizeof(Symbols));

  const std::string Names = std::string(1, '\0') + Name + '\0';
  Sections[3].sh_name = 15;
  Sections[3].sh_type = SHT_STRTAB;
  Sections[3].sh_offset = Bytes.size();
  Sections[3].sh_size = Names.size();
  Sections[3].sh_addralign = 1;
  Bytes += Names;
  constexpr char SectionNames[] = "\0.text\0.symtab\0.strtab\0.shstrtab";
  Sections[4].sh_name = 23;
  Sections[4].sh_type = SHT_STRTAB;
  Sections[4].sh_offset = Bytes.size();
  Sections[4].sh_size = sizeof(SectionNames);
  Sections[4].sh_addralign = 1;
  Bytes.append(SectionNames, sizeof(SectionNames));
  Bytes.resize((Bytes.size() + 7) & ~size_t(7), '\0');
  Header.e_shoff = Bytes.size();
  Header.e_shnum = Sections.size();
  Header.e_shstrndx = 4;
  Bytes.append(reinterpret_cast<const char *>(Sections.data()),
               sizeof(Sections));
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  return Bytes;
}

class SessionCAPITest : public ::testing::Test {
protected:
  void SetUp() override {
    static std::atomic<unsigned> Sequence{0};
    const auto Stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path TemporaryRoot =
        std::filesystem::temp_directory_path();
    for (unsigned Attempt = 0; Attempt < 100; ++Attempt) {
      auto Candidate =
          TemporaryRoot / ("neverd-session-" + std::to_string(Stamp) + "-" +
                           std::to_string(Sequence.fetch_add(1)));
      std::error_code Error;
      if (std::filesystem::create_directory(Candidate, Error)) {
        Directory = std::move(Candidate);
        break;
      }
      ASSERT_FALSE(Error) << Error.message();
    }
    ASSERT_FALSE(Directory.empty());
    Session = neverd_session_create();
    ASSERT_NE(Session, nullptr);
  }

  void TearDown() override {
    neverd_session_destroy(Session);
    if (!Directory.empty()) {
      std::error_code Error;
      std::filesystem::remove_all(Directory, Error);
      EXPECT_FALSE(Error) << Error.message();
    }
  }

  std::string write(std::string_view Name, std::string_view Text) {
    const std::string Path = (Directory / Name).string();
    std::filesystem::create_directories(
        std::filesystem::path(Path).parent_path());
    std::ofstream Output(Path, std::ios::binary);
    Output.write(Text.data(), static_cast<std::streamsize>(Text.size()));
    Output.close();
    EXPECT_TRUE(Output) << "cannot write fixture " << Path;
    return Path;
  }

  /// Build the C files \p Texts as one native executable named \p Name with
  /// the host compiler, retaining its symbol names; empty if it does not build.
  std::string buildProgramFrom(const std::string &Name,
                               const std::vector<std::string_view> &Texts) {
    std::vector<std::string> Sources;
    for (size_t I = 0; I < Texts.size(); ++I)
      Sources.push_back(write(Name + std::to_string(I) + ".c", Texts[I]));
    std::string Binary = (Directory / Name).string();
    std::vector<llvm::StringRef> Arguments = {NEVERD_RUNTIME_FIXTURE_COMPILER,
                                              "-O1"};
#ifdef _WIN32
    Binary += ".exe";
    // The MSVC target does not accept ELF PIE options. A matching linker MAP
    // supplies the function and data names a PE executable otherwise omits,
    // without introducing debug types into these signature-inference tests.
    const std::string Map =
        "-Wl,/map:" + (Directory / (Name + ".map")).string();
    Arguments.push_back(Map);
#else
    Arguments.insert(Arguments.end(), {"-fPIE", "-pie"});
#endif
    Arguments.insert(Arguments.end(), Sources.begin(), Sources.end());
    Arguments.insert(Arguments.end(), {"-o", Binary});
    std::string Message;
    const int Built =
        llvm::sys::ExecuteAndWait(NEVERD_RUNTIME_FIXTURE_COMPILER, Arguments,
                                  std::nullopt, {}, 60, 0, &Message);
    EXPECT_EQ(Built, 0) << Message;
    return Built == 0 ? Binary : std::string();
  }

  /// Build one source through the same host-format contract as multiple files.
  std::string buildProgram(const std::string &Name, std::string_view Text) {
    return buildProgramFrom(Name, {Text});
  }

  /// Builds \p Text as the program \p Name, decompiles it whole, builds the
  /// unit again and expects both programs to exit with \p ExitCode.
  void expectBuildsAgain(const std::string &Name, std::string_view Text,
                         int ExitCode) {
    const auto Run = [](const std::string &Program,
                        std::vector<llvm::StringRef> Arguments,
                        std::string &Message) {
      return llvm::sys::ExecuteAndWait(Program, Arguments, std::nullopt, {}, 60,
                                       0, &Message);
    };
    const std::string Program = buildProgram(Name, Text);
    ASSERT_FALSE(Program.empty());
    std::string Message;
    ASSERT_EQ(Run(Program, {Program}, Message), ExitCode) << Message;
    ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1)
        << takeString(neverd_last_error(Session));
    const std::string Unit =
        takeString(neverd_decompile_all(Session, Program.c_str(), 0, 0, 0));
    ASSERT_FALSE(Unit.empty()) << takeString(neverd_last_error(Session));
    EXPECT_EQ(Unit.find("neverd.not-decompiled"), std::string::npos) << Unit;
    const std::string Source = write(Name + "-again.c", Unit);
    const std::string Again = (Directory / (Name + "-again")).string();
    ASSERT_EQ(Run(NEVERD_RUNTIME_FIXTURE_COMPILER,
                  {NEVERD_RUNTIME_FIXTURE_COMPILER, "-O1",
                   "-fno-strict-aliasing", "-w", Source, "-o", Again},
                  Message),
              0)
        << Message << Unit;
    EXPECT_EQ(Run(Again, {Again}, Message), ExitCode) << Message << Unit;
  }

  void expectSignatureJSONName(const std::string &Name,
                               const std::string &Aliases = "",
                               const std::vector<std::string> &Listed = {}) {
    const auto Input =
        write("signature-input.elf", makeNamedNativeELF("entry"));
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
        << takeString(neverd_last_error(Session));
    const neverd_va_t Entry = neverd_session_entry_addr(Session);
    ASSERT_EQ(neverd_func_count(Session), 1);
    const auto Pattern =
        write("signature-library.pat",
              "B807000000C3 00 0000 0006 :0000 " + Name + Aliases + "\n");
    ASSERT_EQ(neverd_apply_signature_file(Session, Pattern.c_str()), 1)
        << takeString(neverd_last_error(Session));
    EXPECT_EQ(neverd_sig_match_count(Session), 1);
    const std::string Text = takeString(neverd_sig_matches_json(Session));
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(static_cast<bool>(Parsed))
        << llvm::toString(Parsed.takeError());
    const auto *Matches = Parsed->getAsArray();
    ASSERT_NE(Matches, nullptr);
    ASSERT_EQ(Matches->size(), 1U);
    const auto *Match = (*Matches)[0].getAsObject();
    ASSERT_NE(Match, nullptr);
    EXPECT_EQ(Match->getString("name"), Name);
    EXPECT_EQ(Match->getString("library"), "signature-library");
    EXPECT_EQ(Match->getInteger("func_len"), 6);
    EXPECT_EQ(Match->getBoolean("confirmed"), false);
    const auto *AliasArray = Match->getArray("aliases");
    if (Listed.empty()) {
      EXPECT_EQ(AliasArray, nullptr);
    } else {
      ASSERT_NE(AliasArray, nullptr);
      std::vector<std::string> Seen;
      for (const llvm::json::Value &Alias : *AliasArray)
        Seen.push_back(Alias.getAsString().value_or("").str());
      EXPECT_EQ(Seen, Listed);
    }
    const auto Address = Match->getString("addr");
    ASSERT_TRUE(Address.has_value());
    uint64_t ParsedAddress = 0;
    ASSERT_FALSE(Address->getAsInteger(0, ParsedAddress));
    EXPECT_EQ(ParsedAddress, Entry);
    EXPECT_EQ(neverd_sig_match_count(Session), 1);
  }

  void expectQueryJSONFileSpelling(const std::string &Input) {
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
        << takeString(neverd_last_error(Session));
    EXPECT_EQ(takeString(neverd_session_file_path(Session)), Input);

    auto Headers = llvm::json::parse(takeString(neverd_headers_json(Session)));
    ASSERT_TRUE(static_cast<bool>(Headers))
        << llvm::toString(Headers.takeError());
    const auto *HeaderObject = Headers->getAsObject();
    ASSERT_NE(HeaderObject, nullptr);
    EXPECT_EQ(HeaderObject->getString("file_path"), Input);

    auto Dashboard =
        llvm::json::parse(takeString(neverd_dashboard_json(Session)));
    ASSERT_TRUE(static_cast<bool>(Dashboard))
        << llvm::toString(Dashboard.takeError());
    const auto *DashboardObject = Dashboard->getAsObject();
    ASSERT_NE(DashboardObject, nullptr);
    const auto *File = DashboardObject->getObject("file");
    ASSERT_NE(File, nullptr);
    EXPECT_EQ(File->getString("path"), Input);
    EXPECT_EQ(File->getString("name"),
              std::filesystem::path(Input).filename().string());
    EXPECT_EQ(takeString(neverd_session_file_path(Session)), Input);
  }

  void expectDecompileDiff(const std::string &OtherCode, bool Identical) {
    const auto Input = write("diff-original.evm", "6001600055");
    const auto OtherInput = write("diff-other.evm", OtherCode);
    std::unique_ptr<void, decltype(&neverd_session_destroy)> Other(
        neverd_session_create(), &neverd_session_destroy);
    ASSERT_NE(Other.get(), nullptr);
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
        << takeString(neverd_last_error(Session));
    ASSERT_EQ(neverd_session_load(Other.get(), OtherInput.c_str()), 1)
        << takeString(neverd_last_error(Other.get()));
    ASSERT_EQ(neverd_session_analyze(Session), 1)
        << takeString(neverd_last_error(Session));
    ASSERT_EQ(neverd_session_analyze(Other.get()), 1)
        << takeString(neverd_last_error(Other.get()));
    const std::string ExpectedA = takeString(neverd_decompile(Session, 0));
    const std::string ExpectedB = takeString(neverd_decompile(Other.get(), 0));
    ASSERT_FALSE(ExpectedA.empty());
    ASSERT_FALSE(ExpectedB.empty());
    ASSERT_EQ(ExpectedA == ExpectedB, Identical);

    auto Parsed = llvm::json::parse(
        takeString(neverd_diff_decompile(Session, 0, Other.get(), 0)));
    ASSERT_TRUE(static_cast<bool>(Parsed))
        << llvm::toString(Parsed.takeError());
    const auto *Object = Parsed->getAsObject();
    ASSERT_NE(Object, nullptr);
    EXPECT_EQ(Object->getString("code_a"), ExpectedA);
    EXPECT_EQ(Object->getString("code_b"), ExpectedB);
    EXPECT_EQ(Object->getBoolean("identical"), Identical);
  }

  std::string readSidecar(std::string_view Name) {
    std::ifstream Input(Directory / Name, std::ios::binary);
    EXPECT_TRUE(Input.is_open());
    return std::string(std::istreambuf_iterator<char>(Input),
                       std::istreambuf_iterator<char>());
  }

  void expectPersistedRows(const std::string &Text, llvm::StringRef ValueField,
                           const std::map<uint64_t, std::string> &Expected) {
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(static_cast<bool>(Parsed))
        << llvm::toString(Parsed.takeError());
    const auto *Rows = Parsed->getAsArray();
    ASSERT_NE(Rows, nullptr);
    ASSERT_EQ(Rows->size(), Expected.size());
    std::map<uint64_t, std::string> Actual;
    for (const auto &Row : *Rows) {
      const auto *Object = Row.getAsObject();
      ASSERT_NE(Object, nullptr);
      const auto Address = Object->getString("addr");
      const auto Value = Object->getString(ValueField);
      ASSERT_TRUE(Address.has_value());
      ASSERT_TRUE(Value.has_value());
      ASSERT_TRUE(Address->starts_with("0x"));
      uint64_t Key = 0;
      ASSERT_FALSE(Address->drop_front(2).getAsInteger(16, Key));
      ASSERT_TRUE(Actual.emplace(Key, Value->str()).second);
    }
    EXPECT_EQ(Actual, Expected);
  }

  std::filesystem::path Directory;
  neverd_session_t Session = nullptr;
};

TEST_F(SessionCAPITest, InterpreterRecoveryV2RejectsTruncationBeforeTailReads) {
  for (auto Recover :
       {neverd_devirtualize_source_v2, neverd_devirtualize_machine_source_v2}) {
    // The v2 entry point must not read beyond a caller's accessible prefix.
    size_t SizeOnly = sizeof(size_t);
    neverd_devirtualize_options_v1 V1Only{};
    V1Only.struct_size = sizeof(V1Only);
    neverd_devirtualize_options_v2 Partial{};
    Partial.base.struct_size = sizeof(Partial) - 1;
    for (const auto *Options :
         {reinterpret_cast<const neverd_devirtualize_options_v2 *>(&SizeOnly),
          reinterpret_cast<const neverd_devirtualize_options_v2 *>(&V1Only),
          static_cast<const neverd_devirtualize_options_v2 *>(&Partial)}) {
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, 0, Options, &Report), nullptr);
      const std::string Text = takeString(Report);
      EXPECT_NE(Text.find("complete v2 structure"), std::string::npos);
    }
  }
}

TEST_F(SessionCAPITest, InterpreterRecoveryV2RejectsBothReservedFields) {
  for (auto Recover :
       {neverd_devirtualize_source_v2, neverd_devirtualize_machine_source_v2}) {
    for (bool Extension : {false, true}) {
      neverd_devirtualize_options_v2 Options{};
      Options.base.struct_size = sizeof(Options);
      if (Extension)
        Options.reserved = 1;
      else
        Options.base.reserved = 1;
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, 0, &Options, &Report), nullptr);
      auto Parsed = llvm::json::parse(takeString(Report));
      ASSERT_TRUE(static_cast<bool>(Parsed));
      const auto *Object = Parsed->getAsObject();
      ASSERT_NE(Object, nullptr);
      EXPECT_EQ(Object->getBoolean("complete"), false);
      EXPECT_EQ(Object->getString("error"),
                Extension ? "invalid devirtualize v2 flags"
                          : "invalid devirtualize flags");
    }
    const char *Report = "previous";
    EXPECT_EQ(Recover(nullptr, 0, nullptr, &Report), nullptr);
    EXPECT_EQ(Report, nullptr);
  }
}

TEST_F(SessionCAPITest,
       InterpreterRecoveryVersionsPreserveDefaultsAndFutureTails) {
  const auto Input = write("recovery-options.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  // The v1 layout, including its tail padding, is frozen on the supported
  // 64-bit ABI. v2 adds fields after that complete base, not inside padding.
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v2, base), 0u);
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v2, max_control_refinements),
            sizeof(neverd_devirtualize_options_v1));
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v3, base), 0u);
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v3, max_control_fields),
            sizeof(neverd_devirtualize_options_v2));
  if (sizeof(void *) == 8) {
    EXPECT_EQ(sizeof(neverd_devirtualize_options_v1), 72u);
    EXPECT_EQ(sizeof(neverd_devirtualize_options_v2), 80u);
    EXPECT_EQ(sizeof(neverd_devirtualize_options_v3), 96u);
  }
  for (bool Machine : {false, true}) {
    SCOPED_TRACE(Machine);
    const auto V1 = Machine ? neverd_devirtualize_machine_source_v1
                            : neverd_devirtualize_source_v1;
    const auto V2 = Machine ? neverd_devirtualize_machine_source_v2
                            : neverd_devirtualize_source_v2;
    const auto V3 = Machine ? neverd_devirtualize_machine_source_v3
                            : neverd_devirtualize_source_v3;
    const auto Check = [&](auto Recover, const auto *Options,
                           uint32_t ExpectedBudget, uint32_t Fields = 16,
                           uint32_t Queries = 4096) {
      const char *Report = nullptr;
      const std::string Source =
          takeString(Recover(Session, Entry, Options, &Report));
      const std::string Evidence = takeString(Report);
      ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
      auto Parsed = llvm::json::parse(Evidence);
      ASSERT_TRUE(static_cast<bool>(Parsed));
      const auto *Object = Parsed->getAsObject();
      ASSERT_NE(Object, nullptr);
      EXPECT_EQ(Object->getBoolean("complete"), true);
      EXPECT_EQ(Object->getInteger("maxControlRefinements"), ExpectedBudget);
      EXPECT_EQ(Object->getInteger("maxControlFields"), Fields);
      EXPECT_EQ(Object->getInteger("maxSolverQueries"), Queries);
      EXPECT_EQ(Object->getString("sourceABI"),
                Machine ? "x64-machine-state-v1" : "ordinary-source");
    };
    Check(V1, static_cast<const neverd_devirtualize_options_v1 *>(nullptr), 16);
    Check(V2, static_cast<const neverd_devirtualize_options_v2 *>(nullptr), 16);
    Check(V3, static_cast<const neverd_devirtualize_options_v3 *>(nullptr), 16);
    neverd_devirtualize_options_v2 Options{};
    Options.base.struct_size = sizeof(Options);
    Check(V2, &Options, 16);
    for (uint32_t Limit : {1u, 37u}) {
      Options.max_control_refinements = Limit;
      Check(V2, &Options, Limit);
    }
    // An older caller/library treats every future byte as opaque, even when
    // it happens to resemble a newer version's budget or reserved field.
    Options.reserved = ~uint32_t{0};
    Check(V1, &Options.base, 16);
    struct FutureOptions {
      neverd_devirtualize_options_v2 Known;
      uint64_t Opaque;
    } Future{};
    Future.Known.base.struct_size = sizeof(Future);
    Future.Known.max_control_refinements = 23;
    Future.Opaque = ~uint64_t{0};
    Check(V2, &Future.Known, 23);

    neverd_devirtualize_options_v3 Budgets{};
    Budgets.base.base.struct_size = sizeof(Budgets);
    Check(V3, &Budgets, 16);
    Budgets.base.max_control_refinements = 29;
    Budgets.max_control_fields = 53;
    Budgets.max_solver_queries = 17000;
    Check(V3, &Budgets, 29, 53, 17000);
    Budgets.reserved = ~uint32_t{0};
    Check(V2, &Budgets.base, 29);
    Check(V1, &Budgets.base.base, 16);
    struct FutureBudgets {
      neverd_devirtualize_options_v3 Known;
      uint64_t Opaque;
    } FutureBudget{};
    FutureBudget.Known.base.base.struct_size = sizeof(FutureBudget);
    FutureBudget.Known.max_control_fields = 31;
    FutureBudget.Known.max_solver_queries = 5000;
    FutureBudget.Opaque = ~uint64_t{0};
    Check(V3, &FutureBudget.Known, 16, 31, 5000);
  }
}

TEST_F(SessionCAPITest,
       InterpreterRecoveryV3RejectsTruncationAndReservedFields) {
  for (auto Recover :
       {neverd_devirtualize_source_v3, neverd_devirtualize_machine_source_v3}) {
    size_t SizeOnly = sizeof(size_t);
    neverd_devirtualize_options_v2 V2Only{};
    V2Only.base.struct_size = sizeof(V2Only);
    neverd_devirtualize_options_v3 Partial{};
    Partial.base.base.struct_size = sizeof(Partial) - 1;
    for (const auto *Options :
         {reinterpret_cast<const neverd_devirtualize_options_v3 *>(&SizeOnly),
          reinterpret_cast<const neverd_devirtualize_options_v3 *>(&V2Only),
          static_cast<const neverd_devirtualize_options_v3 *>(&Partial)}) {
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, 0, Options, &Report), nullptr);
      EXPECT_NE(takeString(Report).find("complete v3 structure"),
                std::string::npos);
    }
    for (unsigned Version = 1; Version <= 3; ++Version) {
      neverd_devirtualize_options_v3 Options{};
      Options.base.base.struct_size = sizeof(Options);
      if (Version == 1)
        Options.base.base.reserved = 1;
      else if (Version == 2)
        Options.base.reserved = 1;
      else
        Options.reserved = 1;
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, 0, &Options, &Report), nullptr);
      auto Parsed = llvm::json::parse(takeString(Report));
      ASSERT_TRUE(static_cast<bool>(Parsed));
      const auto *Object = Parsed->getAsObject();
      ASSERT_NE(Object, nullptr);
      EXPECT_EQ(Object->getBoolean("complete"), false);
      EXPECT_EQ(Object->getString("error"),
                Version == 1   ? "invalid devirtualize flags"
                : Version == 2 ? "invalid devirtualize v2 flags"
                               : "invalid devirtualize v3 flags");
    }
    const char *Report = "previous";
    EXPECT_EQ(Recover(nullptr, 0, nullptr, &Report), nullptr);
    EXPECT_EQ(Report, nullptr);
  }
}

TEST_F(SessionCAPITest,
       InterpreterRecoveryV4RejectsTruncatedAndInvalidOptions) {
  for (auto Recover :
       {neverd_devirtualize_source_v4, neverd_devirtualize_machine_source_v4}) {
    size_t SizeOnly = sizeof(size_t);
    neverd_devirtualize_options_v3 V3Only{};
    V3Only.base.base.struct_size = sizeof(V3Only);
    neverd_devirtualize_options_v4 Partial{};
    Partial.base.base.base.struct_size = sizeof(Partial) - 1;
    for (const auto *Options :
         {reinterpret_cast<const neverd_devirtualize_options_v4 *>(&SizeOnly),
          reinterpret_cast<const neverd_devirtualize_options_v4 *>(&V3Only),
          static_cast<const neverd_devirtualize_options_v4 *>(&Partial)}) {
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, 0, Options, &Report), nullptr);
      EXPECT_NE(takeString(Report).find("complete v4 structure"),
                std::string::npos);
    }
    for (unsigned Mutation = 0; Mutation != 5; ++Mutation) {
      neverd_devirtualize_options_v4 Options{};
      Options.base.base.base.struct_size = sizeof(Options);
      const char *Expected = nullptr;
      switch (Mutation) {
      case 0:
        Options.base.base.base.reserved = 1;
        Expected = "invalid devirtualize flags";
        break;
      case 1:
        Options.base.base.reserved = 1;
        Expected = "invalid devirtualize v2 flags";
        break;
      case 2:
        Options.base.reserved = 1;
        Expected = "invalid devirtualize v3 flags";
        break;
      case 3:
        Options.flags = 4;
        Expected = "invalid devirtualize v4 flags";
        break;
      case 4:
        Options.entry_frame_begin = -16;
        Expected = "entry frame endpoints require the bounds flag";
        break;
      }
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, 0, &Options, &Report), nullptr);
      auto Parsed = llvm::json::parse(takeString(Report));
      ASSERT_TRUE(static_cast<bool>(Parsed));
      const auto *Object = Parsed->getAsObject();
      ASSERT_NE(Object, nullptr);
      EXPECT_EQ(Object->getBoolean("complete"), false);
      EXPECT_EQ(Object->getString("error"), Expected);
    }
    const char *Report = "previous";
    EXPECT_EQ(Recover(nullptr, 0, nullptr, &Report), nullptr);
    EXPECT_EQ(Report, nullptr);
  }
}

TEST_F(SessionCAPITest, InterpreterRecoveryV4PreservesOldAndFutureLayouts) {
  const auto Input = write("recovery-v4-layout.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v4, base), 0u);
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v4, max_chained_transfers),
            sizeof(neverd_devirtualize_options_v3));
  if (sizeof(void *) == 8)
    EXPECT_EQ(sizeof(neverd_devirtualize_options_v4), 120u);
  for (bool Machine : {false, true}) {
    const auto V1 = Machine ? neverd_devirtualize_machine_source_v1
                            : neverd_devirtualize_source_v1;
    const auto V2 = Machine ? neverd_devirtualize_machine_source_v2
                            : neverd_devirtualize_source_v2;
    const auto V3 = Machine ? neverd_devirtualize_machine_source_v3
                            : neverd_devirtualize_source_v3;
    const auto V4 = Machine ? neverd_devirtualize_machine_source_v4
                            : neverd_devirtualize_source_v4;
    const auto Check = [&](auto Recover, const auto *Options, uint32_t Chain,
                           bool Discovery) {
      const char *Report = nullptr;
      const auto Source = takeString(Recover(Session, Entry, Options, &Report));
      const auto Evidence = takeString(Report);
      ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
      auto Parsed = llvm::json::parse(Evidence);
      ASSERT_TRUE(static_cast<bool>(Parsed));
      const auto *Object = Parsed->getAsObject();
      ASSERT_NE(Object, nullptr);
      EXPECT_EQ(Object->getBoolean("complete"), true);
      EXPECT_EQ(Object->getInteger("maxChainedTransfers"), Chain);
      EXPECT_EQ(Object->getBoolean("discoverControlState"), Discovery);
      const auto *Bounds = Object->get("entryFrameBounds");
      ASSERT_NE(Bounds, nullptr);
      EXPECT_TRUE(Bounds->getAsNull().has_value());
      EXPECT_EQ(Source.find("Numeric entry-RSP precondition"),
                std::string::npos);
    };
    Check(V4, static_cast<const neverd_devirtualize_options_v4 *>(nullptr), 0,
          true);
    neverd_devirtualize_options_v4 Options{};
    Options.base.base.base.struct_size = sizeof(Options);
    Check(V4, &Options, 0, true);
    Options.max_chained_transfers = 7;
    Options.flags = NEVERD_DEVIRTUALIZE_V4_DISABLE_CONTROL_DISCOVERY;
    Check(V4, &Options, 7, false);
    Options.flags = ~uint32_t{0};
    Options.entry_frame_begin = INT64_MIN;
    Options.entry_frame_end = INT64_MAX;
    Check(V1, &Options.base.base.base, 0, true);
    Check(V2, &Options.base.base, 0, true);
    Check(V3, &Options.base, 0, true);
    struct FutureOptions {
      neverd_devirtualize_options_v4 Known;
      uint64_t Opaque;
    } Future{};
    Future.Known.base.base.base.struct_size = sizeof(Future);
    Future.Known.max_chained_transfers = 5;
    Future.Opaque = UINT64_MAX;
    Check(V4, &Future.Known, 5, true);
  }
}

TEST_F(SessionCAPITest,
       InterpreterRecoveryV7ChecksWorkBudgetsAndPreservesLayouts) {
  const auto Input = write("recovery-work-budgets.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v7, max_node_evaluations),
            sizeof(neverd_devirtualize_options_v6));
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v7, max_discovery_visits),
            sizeof(neverd_devirtualize_options_v6) + sizeof(uint32_t));
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v7, flags),
            sizeof(neverd_devirtualize_options_v6) + 2 * sizeof(uint32_t));
  for (auto Recover :
       {neverd_devirtualize_source_v7, neverd_devirtualize_machine_source_v7}) {
    size_t SizeOnly = sizeof(size_t);
    neverd_devirtualize_options_v7 Partial{};
    Partial.base.base.base.base.base.base.struct_size = sizeof(Partial) - 1;
    for (const auto *O :
         {reinterpret_cast<const neverd_devirtualize_options_v7 *>(&SizeOnly),
          static_cast<const neverd_devirtualize_options_v7 *>(&Partial)}) {
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, Entry, O, &Report), nullptr);
      EXPECT_NE(takeString(Report).find("complete v7 structure"),
                std::string::npos);
    }
    const char *NullReport = "previous";
    EXPECT_EQ(Recover(nullptr, Entry, nullptr, &NullReport), nullptr);
    EXPECT_EQ(NullReport, nullptr);
    const char *DefaultReport = nullptr;
    EXPECT_FALSE(
        takeString(Recover(Session, Entry, nullptr, &DefaultReport)).empty());
    auto Default = llvm::json::parse(takeString(DefaultReport));
    ASSERT_TRUE(bool(Default));
    EXPECT_EQ(Default->getAsObject()->getInteger("maxNodeEvaluations"), 16384);
    EXPECT_EQ(Default->getAsObject()->getInteger("maxDiscoveryVisits"), 65536);
    EXPECT_EQ(
        Default->getAsObject()->getBoolean("stopChainingAtRepeatedDestination"),
        false);
    for (bool LLVM : {false, true})
      for (unsigned Case = 0; Case < 3; ++Case) {
        struct Future {
          neverd_devirtualize_options_v7 Options;
          uint64_t Opaque;
        } F{};
        auto &O = F.Options;
        auto &Base = O.base.base.base.base.base.base;
        Base.struct_size = sizeof(F);
        Base.use_llvm = LLVM;
        F.Opaque = UINT64_MAX;
        O.max_node_evaluations = Case == 0 ? 0 : Case == 1 ? 19 : UINT32_MAX;
        O.max_discovery_visits = Case == 0 ? 0 : Case == 1 ? 37 : UINT32_MAX;
        O.flags = Case == 0 ? 0 : NEVERD_DEVIRTUALIZE_V7_STOP_CHAIN_AT_REPEAT;
        O.base.base.base.max_chained_transfers = Case == 2 ? 8 : 0;
        const char *Report = nullptr;
        ASSERT_FALSE(takeString(Recover(Session, Entry, &O, &Report)).empty())
            << takeString(neverd_last_error(Session));
        auto Parsed = llvm::json::parse(takeString(Report));
        ASSERT_TRUE(bool(Parsed));
        EXPECT_EQ(
            Parsed->getAsObject()->getInteger("maxNodeEvaluations"),
            int64_t(O.max_node_evaluations ? O.max_node_evaluations : 16384));
        EXPECT_EQ(
            Parsed->getAsObject()->getInteger("maxDiscoveryVisits"),
            int64_t(O.max_discovery_visits ? O.max_discovery_visits : 65536));
        EXPECT_EQ(Parsed->getAsObject()->getBoolean(
                      "stopChainingAtRepeatedDestination"),
                  Case != 0);
      }
    for (unsigned Bad = 0; Bad < 6; ++Bad) {
      neverd_devirtualize_options_v7 O{};
      O.base.base.base.base.base.base.struct_size = sizeof(O);
      if (Bad == 0)
        O.base.base.base.base.base.base.reserved = 1;
      else if (Bad == 1)
        O.base.base.base.base.base.reserved = 1;
      else if (Bad == 2)
        O.base.base.base.base.reserved = 1;
      else if (Bad == 3)
        O.base.base.base.flags = UINT32_MAX;
      else if (Bad == 4)
        O.base.flags = UINT32_MAX;
      else
        O.flags = UINT32_MAX;
      EXPECT_EQ(Recover(Session, Entry, &O, nullptr), nullptr);
    }
  }
  neverd_devirtualize_options_v7 Future{};
  Future.base.base.base.base.base.base.struct_size = sizeof(Future);
  Future.max_node_evaluations = Future.max_discovery_visits = 1;
  Future.flags = UINT32_MAX;
  const auto CheckOld = [&](auto Recover, const auto *Options) {
    const char *Report = nullptr;
    ASSERT_FALSE(takeString(Recover(Session, Entry, Options, &Report)).empty());
    auto Parsed = llvm::json::parse(takeString(Report));
    ASSERT_TRUE(bool(Parsed));
    EXPECT_EQ(Parsed->getAsObject()->getInteger("maxNodeEvaluations"), 16384);
    EXPECT_EQ(Parsed->getAsObject()->getInteger("maxDiscoveryVisits"), 65536);
    EXPECT_EQ(
        Parsed->getAsObject()->getBoolean("stopChainingAtRepeatedDestination"),
        false);
  };
  CheckOld(neverd_devirtualize_source_v1,
           &Future.base.base.base.base.base.base);
  CheckOld(neverd_devirtualize_machine_source_v1,
           &Future.base.base.base.base.base.base);
  CheckOld(neverd_devirtualize_source_v2, &Future.base.base.base.base.base);
  CheckOld(neverd_devirtualize_machine_source_v2,
           &Future.base.base.base.base.base);
  CheckOld(neverd_devirtualize_source_v3, &Future.base.base.base.base);
  CheckOld(neverd_devirtualize_machine_source_v3, &Future.base.base.base.base);
  CheckOld(neverd_devirtualize_source_v4, &Future.base.base.base);
  CheckOld(neverd_devirtualize_machine_source_v4, &Future.base.base.base);
  CheckOld(neverd_devirtualize_source_v5, &Future.base.base);
  CheckOld(neverd_devirtualize_machine_source_v5, &Future.base.base);
  CheckOld(neverd_devirtualize_source_v6, &Future.base);
  CheckOld(neverd_devirtualize_machine_source_v6, &Future.base);
}

TEST_F(SessionCAPITest,
       InterpreterRecoveryV8KeepsDestinationCapsAndOlderTailsSeparate) {
  const auto Input = write("recovery-chain-visits.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v8,
                     max_chained_visits_per_destination),
            sizeof(neverd_devirtualize_options_v7));
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v8, reserved),
            sizeof(neverd_devirtualize_options_v7) + sizeof(uint32_t));
  for (auto Recover :
       {neverd_devirtualize_source_v8, neverd_devirtualize_machine_source_v8}) {
    size_t SizeOnly = sizeof(size_t);
    neverd_devirtualize_options_v8 Partial{};
    Partial.base.base.base.base.base.base.base.struct_size =
        sizeof(Partial) - 1;
    for (const auto *O :
         {reinterpret_cast<const neverd_devirtualize_options_v8 *>(&SizeOnly),
          static_cast<const neverd_devirtualize_options_v8 *>(&Partial)}) {
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, Entry, O, &Report), nullptr);
      EXPECT_NE(takeString(Report).find("complete v8 structure"),
                std::string::npos);
    }
    const char *NullReport = "previous";
    EXPECT_EQ(Recover(nullptr, Entry, nullptr, &NullReport), nullptr);
    EXPECT_EQ(NullReport, nullptr);
    const char *DefaultReport = nullptr;
    EXPECT_FALSE(
        takeString(Recover(Session, Entry, nullptr, &DefaultReport)).empty());
    auto Default = llvm::json::parse(takeString(DefaultReport));
    ASSERT_TRUE(bool(Default));
    EXPECT_EQ(
        Default->getAsObject()->getInteger("maxChainedVisitsPerDestination"),
        0);
    EXPECT_EQ(Default->getAsObject()->getInteger(
                  "effectiveChainedVisitsPerDestination"),
              0);
    for (bool LLVM : {false, true})
      for (bool Chain : {false, true})
        for (bool Legacy : {false, true})
          for (uint32_t Visits : {0u, 1u, 2u, UINT32_MAX}) {
            struct Future {
              neverd_devirtualize_options_v8 Options;
              uint64_t Opaque;
            } F{};
            auto &O = F.Options;
            auto &Base = O.base.base.base.base.base.base.base;
            Base.struct_size = sizeof(F);
            Base.use_llvm = LLVM;
            F.Opaque = UINT64_MAX;
            O.max_chained_visits_per_destination = Visits;
            O.base.flags =
                Legacy ? NEVERD_DEVIRTUALIZE_V7_STOP_CHAIN_AT_REPEAT : 0;
            O.base.base.base.base.max_chained_transfers = Chain ? 8 : 0;
            const char *Report = nullptr;
            ASSERT_FALSE(
                takeString(Recover(Session, Entry, &O, &Report)).empty())
                << takeString(neverd_last_error(Session));
            auto Parsed = llvm::json::parse(takeString(Report));
            ASSERT_TRUE(bool(Parsed));
            EXPECT_EQ(Parsed->getAsObject()->getInteger(
                          "maxChainedVisitsPerDestination"),
                      Visits);
            EXPECT_EQ(Parsed->getAsObject()->getInteger(
                          "effectiveChainedVisitsPerDestination"),
                      Chain ? Legacy ? 1 : Visits : 0);
            EXPECT_EQ(Parsed->getAsObject()->getBoolean(
                          "stopChainingAtRepeatedDestination"),
                      Legacy);
          }
    for (unsigned Bad = 0; Bad != 8; ++Bad) {
      neverd_devirtualize_options_v8 O{};
      O.base.base.base.base.base.base.base.struct_size = sizeof(O);
      if (Bad == 0)
        O.reserved = 1;
      else if (Bad == 1)
        O.base.flags = UINT32_MAX;
      else if (Bad == 2)
        O.base.base.flags = UINT32_MAX;
      else if (Bad == 3)
        O.base.base.base.entry_frame_residue = 1;
      else if (Bad == 4)
        O.base.base.base.base.flags = UINT32_MAX;
      else if (Bad == 5)
        O.base.base.base.base.base.reserved = 1;
      else if (Bad == 6)
        O.base.base.base.base.base.base.reserved = 1;
      else
        O.base.base.base.base.base.base.base.reserved = 1;
      EXPECT_EQ(Recover(Session, Entry, &O, nullptr), nullptr);
    }
  }
  neverd_devirtualize_options_v8 Future{};
  Future.base.base.base.base.base.base.base.struct_size = sizeof(Future);
  Future.max_chained_visits_per_destination = UINT32_MAX;
  Future.reserved = UINT32_MAX;
  const auto CheckOld = [&](auto Recover, const auto *Options) {
    const char *Report = nullptr;
    ASSERT_FALSE(takeString(Recover(Session, Entry, Options, &Report)).empty());
    auto Parsed = llvm::json::parse(takeString(Report));
    ASSERT_TRUE(bool(Parsed));
    EXPECT_EQ(
        Parsed->getAsObject()->getInteger("maxChainedVisitsPerDestination"), 0);
    EXPECT_EQ(Parsed->getAsObject()->getInteger(
                  "effectiveChainedVisitsPerDestination"),
              0);
  };
  CheckOld(neverd_devirtualize_source_v1,
           &Future.base.base.base.base.base.base.base);
  CheckOld(neverd_devirtualize_machine_source_v1,
           &Future.base.base.base.base.base.base.base);
  CheckOld(neverd_devirtualize_source_v2,
           &Future.base.base.base.base.base.base);
  CheckOld(neverd_devirtualize_machine_source_v2,
           &Future.base.base.base.base.base.base);
  CheckOld(neverd_devirtualize_source_v3, &Future.base.base.base.base.base);
  CheckOld(neverd_devirtualize_machine_source_v3,
           &Future.base.base.base.base.base);
  CheckOld(neverd_devirtualize_source_v4, &Future.base.base.base.base);
  CheckOld(neverd_devirtualize_machine_source_v4, &Future.base.base.base.base);
  CheckOld(neverd_devirtualize_source_v5, &Future.base.base.base);
  CheckOld(neverd_devirtualize_machine_source_v5, &Future.base.base.base);
  CheckOld(neverd_devirtualize_source_v6, &Future.base.base);
  CheckOld(neverd_devirtualize_machine_source_v6, &Future.base.base);
  CheckOld(neverd_devirtualize_source_v7, &Future.base);
  CheckOld(neverd_devirtualize_machine_source_v7, &Future.base);
}

TEST_F(SessionCAPITest, InterpreterRecoveryV9KeepsProofStrategiesOptIn) {
  const auto Input = write("recovery-store-proofs.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v9, flags),
            sizeof(neverd_devirtualize_options_v8));
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v9, reserved),
            sizeof(neverd_devirtualize_options_v8) + sizeof(uint32_t));
  for (bool Machine : {false, true}) {
    auto Recover = Machine ? neverd_devirtualize_machine_source_v9
                           : neverd_devirtualize_source_v9;
    size_t SizeOnly = sizeof(size_t);
    neverd_devirtualize_options_v9 Partial{};
    Partial.base.base.base.base.base.base.base.base.struct_size =
        sizeof(Partial) - 1;
    for (const auto *O :
         {reinterpret_cast<const neverd_devirtualize_options_v9 *>(&SizeOnly),
          static_cast<const neverd_devirtualize_options_v9 *>(&Partial)}) {
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, Entry, O, &Report), nullptr);
      EXPECT_NE(takeString(Report).find("complete v9 structure"),
                std::string::npos);
    }
    const char *Report = "previous";
    EXPECT_EQ(Recover(nullptr, Entry, nullptr, &Report), nullptr);
    EXPECT_EQ(Report, nullptr);
    ASSERT_FALSE(takeString(Recover(Session, Entry, nullptr, &Report)).empty());
    auto Defaults = llvm::json::parse(takeString(Report));
    ASSERT_TRUE(bool(Defaults));
    EXPECT_EQ(
        Defaults->getAsObject()->getBoolean("proveStoreReturnSlotSeparation"),
        false);
    EXPECT_EQ(Defaults->getAsObject()->getBoolean("proveStoreFrameSeparation"),
              false);
    for (bool LLVM : {false, true})
      for (unsigned Flags : {0u, 1u, 2u, 3u}) {
        struct Future {
          neverd_devirtualize_options_v9 Options;
          uint64_t Opaque;
        } F{};
        F.Opaque = UINT64_MAX;
        auto &O = F.Options;
        auto &Base = O.base.base.base.base.base.base.base.base;
        Base.struct_size = sizeof(F);
        Base.use_llvm = LLVM;
        O.flags = Flags;
        const bool Frame =
            Flags & NEVERD_DEVIRTUALIZE_V9_PROVE_STORE_FRAME_SEPARATION;
        if (Frame && Machine) {
          auto &Bounds = O.base.base.base.base.base;
          Bounds.flags = NEVERD_DEVIRTUALIZE_V4_HAS_ENTRY_FRAME_BOUNDS;
          Bounds.entry_frame_begin = -64;
          Bounds.entry_frame_end = 8;
        }
        Report = nullptr;
        const auto Source = takeString(Recover(Session, Entry, &O, &Report));
        auto Parsed = llvm::json::parse(takeString(Report));
        ASSERT_TRUE(bool(Parsed));
        if (Frame && !Machine) {
          EXPECT_TRUE(Source.empty());
          EXPECT_NE(Parsed->getAsObject()->getString("error")->find(
                        "requires entry frame bounds"),
                    std::string::npos);
          continue;
        }
        ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
        EXPECT_EQ(
            Parsed->getAsObject()->getBoolean("proveStoreReturnSlotSeparation"),
            bool(Flags &
                 NEVERD_DEVIRTUALIZE_V9_PROVE_STORE_RETURN_SLOT_SEPARATION));
        EXPECT_EQ(
            Parsed->getAsObject()->getBoolean("proveStoreFrameSeparation"),
            Frame);
      }
    for (unsigned Bad = 0; Bad != 3; ++Bad) {
      neverd_devirtualize_options_v9 O{};
      O.base.base.base.base.base.base.base.base.struct_size = sizeof(O);
      if (Bad == 0)
        O.flags = 4;
      else if (Bad == 1)
        O.reserved = 1;
      else
        O.base.reserved = 1;
      EXPECT_EQ(Recover(Session, Entry, &O, nullptr), nullptr);
    }
  }
  neverd_devirtualize_options_v9 Future{};
  Future.base.base.base.base.base.base.base.base.struct_size = sizeof(Future);
  Future.flags = Future.reserved = UINT32_MAX;
  for (auto Recover :
       {neverd_devirtualize_source_v8, neverd_devirtualize_machine_source_v8}) {
    const char *Report = nullptr;
    ASSERT_FALSE(
        takeString(Recover(Session, Entry, &Future.base, &Report)).empty());
    auto Parsed = llvm::json::parse(takeString(Report));
    ASSERT_TRUE(bool(Parsed));
    EXPECT_EQ(
        Parsed->getAsObject()->getBoolean("proveStoreReturnSlotSeparation"),
        false);
    EXPECT_EQ(Parsed->getAsObject()->getBoolean("proveStoreFrameSeparation"),
              false);
  }
}

#include "SessionRecoverySourceABITests.inc"

TEST_F(SessionCAPITest,
       InterpreterRecoveryV6ChecksSeparationAndPreservesLayouts) {
  const auto Input = write("recovery-separation.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v6, flags),
            sizeof(neverd_devirtualize_options_v5));
  for (auto Recover :
       {neverd_devirtualize_source_v6, neverd_devirtualize_machine_source_v6}) {
    size_t SizeOnly = sizeof(size_t);
    neverd_devirtualize_options_v6 Partial{};
    Partial.base.base.base.base.base.struct_size = sizeof(Partial) - 1;
    for (const auto *O :
         {reinterpret_cast<const neverd_devirtualize_options_v6 *>(&SizeOnly),
          static_cast<const neverd_devirtualize_options_v6 *>(&Partial)}) {
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, Entry, O, &Report), nullptr);
      EXPECT_NE(takeString(Report).find("complete v6 structure"),
                std::string::npos);
    }
    EXPECT_FALSE(takeString(Recover(Session, Entry, nullptr, nullptr)).empty());
    const char *Report = "previous";
    EXPECT_EQ(Recover(nullptr, Entry, nullptr, &Report), nullptr);
    EXPECT_EQ(Report, nullptr);
  }
  for (bool LLVM : {false, true}) {
    struct Future {
      neverd_devirtualize_options_v6 Options;
      uint64_t Opaque;
    } F{};
    auto &O = F.Options;
    O.base.base.base.base.base.struct_size = sizeof(F);
    O.base.base.base.base.base.use_llvm = LLVM;
    F.Opaque = UINT64_MAX;
    O.flags = NEVERD_DEVIRTUALIZE_V6_EXTERNAL_STORES_DISJOINT_ENTRY_FRAME;
    EXPECT_EQ(
        neverd_devirtualize_machine_source_v6(Session, Entry, &O, nullptr),
        nullptr);
    O.base.base.flags = NEVERD_DEVIRTUALIZE_V4_HAS_ENTRY_FRAME_BOUNDS;
    O.base.base.entry_frame_begin = -32;
    O.base.base.entry_frame_end = 8;
    const char *Report = nullptr;
    const auto Source = takeString(
        neverd_devirtualize_machine_source_v6(Session, Entry, &O, &Report));
    ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
    auto Parsed = llvm::json::parse(takeString(Report));
    ASSERT_TRUE(bool(Parsed));
    EXPECT_EQ(
        Parsed->getAsObject()->getBoolean("externalStoresDisjointEntryFrame"),
        true);
    EXPECT_NE(Source.find("Unchecked external-STORE precondition"),
              std::string::npos);
    EXPECT_EQ(neverd_devirtualize_source_v6(Session, Entry, &O, nullptr),
              nullptr);
    O.flags = 2;
    EXPECT_EQ(
        neverd_devirtualize_machine_source_v6(Session, Entry, &O, nullptr),
        nullptr);
    O.base.base.flags = 0;
    O.base.base.entry_frame_begin = O.base.base.entry_frame_end = 0;
    const auto CheckOld = [&](auto Recover, const auto *Options) {
      const char *OldReport = nullptr;
      EXPECT_FALSE(
          takeString(Recover(Session, Entry, Options, &OldReport)).empty());
      auto Old = llvm::json::parse(takeString(OldReport));
      ASSERT_TRUE(bool(Old));
      EXPECT_EQ(
          Old->getAsObject()->getBoolean("externalStoresDisjointEntryFrame"),
          false);
    };
    CheckOld(neverd_devirtualize_machine_source_v1,
             &O.base.base.base.base.base);
    CheckOld(neverd_devirtualize_machine_source_v2, &O.base.base.base.base);
    CheckOld(neverd_devirtualize_machine_source_v3, &O.base.base.base);
    CheckOld(neverd_devirtualize_machine_source_v4, &O.base.base);
    CheckOld(neverd_devirtualize_machine_source_v5, &O.base);
  }
}

TEST_F(SessionCAPITest, InterpreterRecoveryV5ChecksDomainAndPreservesLayouts) {
  const auto Input = write("recovery-congruence.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  EXPECT_EQ(offsetof(neverd_devirtualize_options_v5, entry_frame_alignment),
            sizeof(neverd_devirtualize_options_v4));
  for (auto Recover :
       {neverd_devirtualize_source_v5, neverd_devirtualize_machine_source_v5}) {
    size_t SizeOnly = sizeof(size_t);
    neverd_devirtualize_options_v5 Partial{};
    Partial.base.base.base.base.struct_size = sizeof(Partial) - 1;
    for (const auto *O :
         {reinterpret_cast<const neverd_devirtualize_options_v5 *>(&SizeOnly),
          static_cast<const neverd_devirtualize_options_v5 *>(&Partial)}) {
      const char *Report = nullptr;
      EXPECT_EQ(Recover(Session, Entry, O, &Report), nullptr);
      EXPECT_NE(takeString(Report).find("complete v5 structure"),
                std::string::npos);
    }
    EXPECT_FALSE(takeString(Recover(Session, Entry, nullptr, nullptr)).empty());
    const char *Report = "previous";
    EXPECT_EQ(Recover(nullptr, Entry, nullptr, &Report), nullptr);
    EXPECT_EQ(Report, nullptr);
  }
  for (bool LLVM : {false, true}) {
    struct Future {
      neverd_devirtualize_options_v5 Options;
      uint64_t Opaque;
    } F{};
    auto &O = F.Options;
    O.base.base.base.base.struct_size = sizeof(F);
    O.base.base.base.base.use_llvm = LLVM;
    F.Opaque = UINT64_MAX;
    for (auto [Alignment, Residue] :
         {std::pair{16u, 3u}, {1u, 0u}, {0x80000000u, 0x7fffffffu}}) {
      O.entry_frame_alignment = Alignment;
      O.entry_frame_residue = Residue;
      const char *Report = nullptr;
      const auto Source = takeString(
          neverd_devirtualize_machine_source_v5(Session, Entry, &O, &Report));
      ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
      auto Parsed = llvm::json::parse(takeString(Report));
      ASSERT_TRUE(bool(Parsed));
      const auto *Domain =
          Parsed->getAsObject()->getObject("entryFrameAlignment");
      ASSERT_NE(Domain, nullptr);
      EXPECT_EQ(Domain->getInteger("alignment"), Alignment);
      EXPECT_EQ(Domain->getInteger("residue"), Residue);
      EXPECT_NE(Source.find("Checked entry RSP modulo"), std::string::npos);
      EXPECT_EQ(neverd_devirtualize_source_v5(Session, Entry, &O, nullptr),
                nullptr);
    }
    for (auto [Alignment, Residue] :
         {std::pair{0u, 1u}, {3u, 0u}, {8u, 8u}, {8u, 9u}}) {
      O.entry_frame_alignment = Alignment;
      O.entry_frame_residue = Residue;
      EXPECT_EQ(
          neverd_devirtualize_machine_source_v5(Session, Entry, &O, nullptr),
          nullptr);
    }
    // Old entry points ignore even an invalid v5 tail.
    const auto CheckOld = [&](auto Recover, const auto *Options) {
      const char *Report = nullptr;
      ASSERT_FALSE(
          takeString(Recover(Session, Entry, Options, &Report)).empty());
      auto Parsed = llvm::json::parse(takeString(Report));
      ASSERT_TRUE(bool(Parsed));
      EXPECT_TRUE(Parsed->getAsObject()
                      ->get("entryFrameAlignment")
                      ->getAsNull()
                      .has_value());
    };
    CheckOld(neverd_devirtualize_machine_source_v1, &O.base.base.base.base);
    CheckOld(neverd_devirtualize_machine_source_v2, &O.base.base.base);
    CheckOld(neverd_devirtualize_machine_source_v3, &O.base.base);
    CheckOld(neverd_devirtualize_machine_source_v4, &O.base);
    O.entry_frame_alignment = O.entry_frame_residue = 0;
    O.max_symbolic_nodes = 1;
    const char *Report = nullptr;
    EXPECT_EQ(
        neverd_devirtualize_machine_source_v5(Session, Entry, &O, &Report),
        nullptr);
    auto Parsed = llvm::json::parse(takeString(Report));
    ASSERT_TRUE(bool(Parsed));
    EXPECT_EQ(Parsed->getAsObject()->getInteger("maxSymbolicNodes"), 1);
    EXPECT_EQ(Parsed->getAsObject()->getString("status"), "budget-exceeded");
    CheckOld(neverd_devirtualize_machine_source_v4, &O.base);
  }
}

TEST_F(SessionCAPITest, InterpreterRecoveryV4PublishesUncheckedBoundsInSource) {
  const auto Input = write("recovery-v4-domain.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  for (bool LLVM : {false, true}) {
    neverd_devirtualize_options_v4 Options{};
    Options.base.base.base.struct_size = sizeof(Options);
    Options.base.base.base.use_llvm = LLVM;
    Options.flags = NEVERD_DEVIRTUALIZE_V4_HAS_ENTRY_FRAME_BOUNDS;
    for (int64_t Begin : {int64_t{-32}, INT64_MIN}) {
      Options.entry_frame_begin = Begin;
      Options.entry_frame_end = 8;
      const char *Report = nullptr;
      const auto Source = takeString(neverd_devirtualize_machine_source_v4(
          Session, Entry, &Options, &Report));
      const auto Evidence = takeString(Report);
      ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
      EXPECT_NE(Source.find("[" + std::to_string(Begin) + ",8)"),
                std::string::npos);
      EXPECT_NE(Source.find("not checked at runtime"), std::string::npos);
      auto Parsed = llvm::json::parse(Evidence);
      ASSERT_TRUE(static_cast<bool>(Parsed));
      const auto *Object = Parsed->getAsObject();
      ASSERT_NE(Object, nullptr);
      const auto *Bounds = Object->getObject("entryFrameBounds");
      ASSERT_NE(Bounds, nullptr);
      EXPECT_EQ(Bounds->getInteger("begin"), Begin);
      EXPECT_EQ(Bounds->getInteger("end"), 8);
      EXPECT_EQ(takeString(neverd_devirtualize_machine_source_v4(
                    Session, Entry, &Options, nullptr)),
                Source);
      EXPECT_EQ(
          neverd_devirtualize_source_v4(Session, Entry, &Options, nullptr),
          nullptr);
      EXPECT_NE(
          takeString(neverd_last_error(Session)).find("machine-state API"),
          std::string::npos);
    }
    for (int64_t End : {int64_t{8}, int64_t{7}}) {
      Options.entry_frame_begin = 8;
      Options.entry_frame_end = End;
      EXPECT_EQ(neverd_devirtualize_machine_source_v4(Session, Entry, &Options,
                                                      nullptr),
                nullptr);
      EXPECT_NE(takeString(neverd_last_error(Session)).find("frame"),
                std::string::npos);
    }
  }
}

TEST_F(SessionCAPITest,
       NativeMobileObserverSeesRawImageBeforeNormalizedPublication) {
  ScopedNativePhaseEnvironment Environment;
  ASSERT_EQ(Environment.set("1"), 0);
  const std::string RawName = "_owned_\xff";
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64);
    const auto Bytes = makeObservedMachO(AArch64, RawName);
    const auto Input =
        write(AArch64 ? "observed-arm64.macho" : "observed-x64.macho", Bytes);
    ObservedMobileImage Observed;
    testing::internal::CaptureStderr();
    const int Status = neverd::sdk::loadNativeMobileSession(
        Session, Input.c_str(), ObservedMobileImage::observe, &Observed);
    const auto Trace = testing::internal::GetCapturedStderr();
    ASSERT_EQ(Status, 1) << takeString(neverd_last_error(Session));
    expectSessionPhasePair(Trace, "completed");
    ASSERT_EQ(Observed.Calls, 1U);
    EXPECT_EQ(Observed.Format, neverd::BinaryFormat::MachO);
    EXPECT_EQ(Observed.Architecture,
              AArch64 ? neverd::Arch::AArch64 : neverd::Arch::X64);
    EXPECT_EQ(Observed.Raw, Bytes);
    EXPECT_EQ(Observed.Names, std::vector<std::string>{RawName});
    ASSERT_EQ(neverd_func_count(Session), 1);
    EXPECT_EQ(neverd_func_entry(Session, 0), 0x100000400ULL);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "_owned_\\xFF");
    EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());

    std::unique_ptr<void, decltype(&neverd_session_destroy)> Public(
        neverd_session_create(), &neverd_session_destroy);
    ASSERT_NE(Public.get(), nullptr);
    ASSERT_EQ(neverd_session_load(Public.get(), Input.c_str()), 1)
        << takeString(neverd_last_error(Public.get()));
    EXPECT_EQ(takeString(neverd_symbols_json(Session)),
              takeString(neverd_symbols_json(Public.get())));
    EXPECT_EQ(takeString(neverd_headers_json(Session)),
              takeString(neverd_headers_json(Public.get())));
    EXPECT_EQ(takeString(neverd_disasm_json(Session, 0x100000400ULL, 2)),
              takeString(neverd_disasm_json(Public.get(), 0x100000400ULL, 2)));
  }
}

TEST_F(SessionCAPITest, NativeMobileLoadRejectsBeforeCallingTheObserver) {
  ScopedNativePhaseEnvironment Environment;
  ASSERT_EQ(Environment.set("1"), 0);
  const auto Valid =
      write("valid-mobile.macho", makeObservedMachO(false, "_owned"));
  const auto Invalid = write("invalid-mobile.macho", "not a Mach-O file");
  const auto ELF = write("other-format.elf", makeNativeELF(false));
  const auto Missing = (Directory / "missing-mobile.macho").string();
  ObservedMobileImage Observed;
  testing::internal::CaptureStderr();
  const int NullStatus = neverd::sdk::loadNativeMobileSession(
      nullptr, Valid.c_str(), ObservedMobileImage::observe, &Observed);
  const auto NullTrace = testing::internal::GetCapturedStderr();
  EXPECT_EQ(NullStatus, 0);
  EXPECT_TRUE(NullTrace.empty());
  EXPECT_EQ(Observed.Calls, 0U);
  struct RejectedInput {
    const char *Path;
    neverd::sdk::NativeMobileMetadataObserver Observer;
    std::string ErrorPrefix;
  };
  const RejectedInput Inputs[] = {
      {nullptr, nullptr, "input path is empty"},
      {"", ObservedMobileImage::observe, "input path is empty"},
      {Valid.c_str(), nullptr, "mobile metadata observer is missing"},
      {Missing.c_str(), ObservedMobileImage::observe, "file not found: "},
      {Invalid.c_str(), ObservedMobileImage::observe,
       "invalid selected Mach-O: "},
      {ELF.c_str(), ObservedMobileImage::observe, "invalid selected Mach-O: "},
  };
  for (const auto &Input : Inputs) {
    SCOPED_TRACE(Input.ErrorPrefix);
    testing::internal::CaptureStderr();
    const int Status = neverd::sdk::loadNativeMobileSession(
        Session, Input.Path, Input.Observer, &Observed);
    const auto Trace = testing::internal::GetCapturedStderr();
    EXPECT_EQ(Status, 0);
    expectSessionPhasePair(Trace, "failed");
    EXPECT_TRUE(
        takeString(neverd_last_error(Session)).starts_with(Input.ErrorPrefix));
    EXPECT_EQ(Observed.Calls, 0U);
    EXPECT_EQ(neverd_session_is_loaded(Session), 0);
    EXPECT_EQ(neverd_func_count(Session), 0);
  }
  ASSERT_EQ(neverd::sdk::loadNativeMobileSession(Session, Valid.c_str(),
                                                 ObservedMobileImage::observe,
                                                 &Observed),
            1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(Observed.Calls, 1U);
  EXPECT_EQ(neverd_session_is_loaded(Session), 1);
}

TEST_F(SessionCAPITest,
       NativeMobileObserverFailurePreservesLoadedAnalysisAndEdits) {
  ScopedNativePhaseEnvironment Environment;
  ASSERT_EQ(Environment.set("0"), 0);
  const auto Original = write("mobile-old.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Original.c_str()), 1);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  const auto IR = takeString(neverd_ir_llvm(Session, 0));
  const auto Source = takeString(neverd_decompile(Session, 0));
  ASSERT_FALSE(IR.empty());
  ASSERT_FALSE(Source.empty());
  neverd_annotation_set(Session, 0, "keep observer failure comment");
  ASSERT_EQ(neverd_rename_func(Session, "evm_entry", "retained_entry"), 0);
  const auto Renames = takeString(neverd_renames_json(Session));
  const auto MissingMap = (Directory / "missing-observer.map").string();
  neverd_session_set_map_path(Session, MissingMap.c_str());
  ASSERT_EQ(Environment.set("1"), 0);
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64);
    const auto Bytes = makeObservedMachO(AArch64, "_replacement");
    const auto Replacement = write("observer-replacement.macho", Bytes);
    ObservedMobileImage Observed;
    // This exact exception must win over the configured missing debug file.
    const auto Reject = [](const neverd::BinaryImage &Image, void *Context) {
      ObservedMobileImage::observe(Image, Context);
      throw MobileObserverFailure();
    };
    testing::internal::CaptureStderr();
    EXPECT_THROW(neverd::sdk::loadNativeMobileSession(
                     Session, Replacement.c_str(), Reject, &Observed),
                 MobileObserverFailure);
    const auto Trace = testing::internal::GetCapturedStderr();
    expectSessionPhasePair(Trace, "aborted");
    EXPECT_EQ(Observed.Calls, 1U);
    EXPECT_EQ(Observed.Raw, Bytes);
    EXPECT_EQ(neverd_session_is_loaded(Session), 1);
    EXPECT_EQ(takeString(neverd_session_file_path(Session)), Original);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "retained_entry");
    EXPECT_EQ(takeString(neverd_annotation_get(Session, 0)),
              "keep observer failure comment");
    EXPECT_EQ(takeString(neverd_renames_json(Session)), Renames);
    EXPECT_EQ(neverd_session_analyze(Session), 1);
    EXPECT_EQ(takeString(neverd_ir_llvm(Session, 0)), IR);
    EXPECT_EQ(takeString(neverd_decompile(Session, 0)), Source);
    std::array<unsigned char, 2> BytesAtEntry{};
    EXPECT_EQ(
        neverd_read_bytes(Session, 0, BytesAtEntry.data(), BytesAtEntry.size()),
        2);
    EXPECT_EQ(BytesAtEntry[1], 1);
  }
}

TEST_F(SessionCAPITest,
       NativeMobileDebugFailureRetainsDecoderAndAllowsReplacement) {
  ScopedNativePhaseEnvironment Environment;
  ASSERT_EQ(Environment.set("0"), 0);
  const auto Original = write("mobile-before.elf", makeNativeELF(false));
  const auto Map = write("mobile-selected.map",
                         "VMA LMA Size Align Out In Symbol\n"
                         "00400078 00400078 00000006 1 .text\n"
                         "00400078 00400078 00000006 1 kept_function\n");
  neverd_session_set_map_path(Session, Map.c_str());
  ASSERT_EQ(neverd_session_load(Session, Original.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Disassembly = takeString(neverd_disasm_json(Session, Entry, 2));
  ASSERT_NE(Disassembly.find("eax"), std::string::npos);
  ASSERT_EQ(takeString(neverd_session_debug_info_kind(Session)), "map");
  const auto Missing = (Directory / "missing-mobile.map").string();
  neverd_session_set_map_path(Session, Missing.c_str());
  ASSERT_EQ(Environment.set("1"), 0);
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64);
    const auto Replacement = write("debug-replacement.macho",
                                   makeObservedMachO(AArch64, "_replacement"));
    ObservedMobileImage Observed;
    testing::internal::CaptureStderr();
    const int Status = neverd::sdk::loadNativeMobileSession(
        Session, Replacement.c_str(), ObservedMobileImage::observe, &Observed);
    const auto Trace = testing::internal::GetCapturedStderr();
    EXPECT_EQ(Status, 0);
    expectSessionPhasePair(Trace, "failed");
    EXPECT_EQ(Observed.Calls, 1U);
    EXPECT_NE(takeString(neverd_last_error(Session)).find("file not found"),
              std::string::npos);
    EXPECT_EQ(takeString(neverd_session_file_path(Session)), Original);
    EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "x86_64");
    EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "map");
    EXPECT_EQ(takeString(neverd_session_debug_info_path(Session)), Map);
    EXPECT_EQ(takeString(neverd_disasm_json(Session, Entry, 2)), Disassembly);
  }
  neverd_session_set_map_path(Session, nullptr);
  const auto Replacement =
      write("successful-mobile.macho", makeObservedMachO(true, "_replacement"));
  ObservedMobileImage Observed;
  ASSERT_EQ(neverd::sdk::loadNativeMobileSession(Session, Replacement.c_str(),
                                                 ObservedMobileImage::observe,
                                                 &Observed),
            1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(Observed.Calls, 1U);
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "aarch64");
  EXPECT_EQ(takeString(neverd_session_file_path(Session)), Replacement);
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "none");
  ASSERT_EQ(neverd_func_count(Session), 1);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "_replacement");
  EXPECT_NE(
      takeString(neverd_disasm_json(Session, 0x100000400ULL, 2)).find("w0"),
      std::string::npos);
}

TEST_F(SessionCAPITest, NativePhaseTraceRequiresExactEnvironmentValue) {
  ScopedNativePhaseEnvironment Environment;
  const char *Values[] = {nullptr, "",   "0",  "01", "11",
                          "true",  "1 ", " 1", "1\n"};
  for (const char *Value : Values) {
    SCOPED_TRACE(Value ? Value : "<unset>");
    ASSERT_EQ(Environment.set(Value), 0);
    const auto Load = capturePhaseLoad(Session, nullptr);
    EXPECT_EQ(Load.Status, 0);
    EXPECT_EQ(Load.Error, "input path is empty");
    EXPECT_TRUE(Load.Diagnostic.empty()) << Load.Diagnostic;
  }
}

TEST_F(SessionCAPITest, NativePhaseTracePreservesLoadFailuresAndExactPairing) {
  ScopedNativePhaseEnvironment Environment;
  const std::string Missing = (Directory / "absent-native.elf").string();
  const std::string Malformed = write("malformed.elf", "not an ELF image");
  const char *Paths[] = {nullptr, "", Missing.c_str(), Malformed.c_str()};
  for (const char *Path : Paths) {
    SCOPED_TRACE(Path ? Path : "<null>");
    ASSERT_EQ(Environment.set(nullptr), 0);
    const auto Before = capturePhaseLoad(Session, Path);
    ASSERT_EQ(Before.Status, 0);
    ASSERT_FALSE(Before.Error.empty());
    ASSERT_TRUE(Before.Diagnostic.empty()) << Before.Diagnostic;
    if (!Path || Path[0] == '\0')
      EXPECT_EQ(Before.Error, "input path is empty");
    else if (Missing == Path)
      EXPECT_EQ(Before.Error, "file not found: " + Missing);

    ASSERT_EQ(Environment.set("1"), 0);
    const auto Traced = capturePhaseLoad(Session, Path);
    EXPECT_EQ(Traced.Status, Before.Status);
    EXPECT_EQ(Traced.Error, Before.Error);
    EXPECT_EQ(neverd_session_is_loaded(Session), 0);
    expectSessionPhasePair(Traced.Diagnostic, "failed");
  }
}

TEST_F(SessionCAPITest, NativePhaseTraceDoesNotTraceNullSessions) {
  ScopedNativePhaseEnvironment Environment;
  ASSERT_EQ(Environment.set("1"), 0);
  const std::string Path = (Directory / "not-opened.elf").string();
  testing::internal::CaptureStderr();
  const int NullPath = neverd_session_load(nullptr, nullptr);
  const int NamedPath = neverd_session_load(nullptr, Path.c_str());
  const std::string Diagnostic = testing::internal::GetCapturedStderr();
  EXPECT_EQ(NullPath, 0);
  EXPECT_EQ(NamedPath, 0);
  EXPECT_TRUE(Diagnostic.empty()) << Diagnostic;
}

TEST_F(SessionCAPITest,
       NativePhaseTracePreservesCompletedNativeLoadsAndReports) {
  ScopedNativePhaseEnvironment Environment;
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64);
    // Load-only native queries expose defined symbols, not pipeline discovery.
    const std::string Path =
        write(AArch64 ? "phase-arm64.elf" : "phase-x64.elf",
              makeNamedNativeELF("phase_entry", 0x400000, AArch64));
    ASSERT_EQ(Environment.set(nullptr), 0);
    const auto Before = capturePhaseLoad(Session, Path.c_str());
    ASSERT_EQ(Before.Status, 1) << Before.Error;
    ASSERT_TRUE(Before.Error.empty());
    ASSERT_TRUE(Before.Diagnostic.empty()) << Before.Diagnostic;
    const std::string Headers = takeString(neverd_headers_json(Session));
    ASSERT_FALSE(Headers.empty());
    const neverd_va_t Entry = neverd_session_entry_addr(Session);
    EXPECT_EQ(Entry, 0x400000u + sizeof(llvm::object::ELF64LE::Ehdr) +
                         sizeof(llvm::object::ELF64LE::Phdr));
    ASSERT_EQ(neverd_func_count(Session), 1);
    const neverd_va_t FunctionEntry = neverd_func_entry(Session, 0);
    const int FunctionSize = neverd_func_size(Session, 0);
    const std::string FunctionName = takeString(neverd_func_name(Session, 0));
    EXPECT_EQ(FunctionEntry, Entry);
    EXPECT_EQ(FunctionSize, AArch64 ? 8 : 6);
    EXPECT_EQ(FunctionName, "phase_entry");

    ASSERT_EQ(Environment.set("1"), 0);
    const auto Traced = capturePhaseLoad(Session, Path.c_str());
    EXPECT_EQ(Traced.Status, Before.Status);
    EXPECT_EQ(Traced.Error, Before.Error);
    expectSessionPhasePair(Traced.Diagnostic, "completed");
    EXPECT_EQ(neverd_session_is_loaded(Session), 1);
    EXPECT_EQ(neverd_session_entry_addr(Session), Entry);
    EXPECT_EQ(takeString(neverd_session_file_path(Session)), Path);
    ASSERT_EQ(neverd_func_count(Session), 1);
    EXPECT_EQ(neverd_func_entry(Session, 0), FunctionEntry);
    EXPECT_EQ(neverd_func_size(Session, 0), FunctionSize);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), FunctionName);
    EXPECT_EQ(takeString(neverd_headers_json(Session)), Headers);
  }
}

#ifndef _WIN32
TEST_F(SessionCAPITest,
       NativePhaseTraceClosedStderrPreservesActualLoadContract) {
  const std::string Input = write("phase-closed.elf", makeNativeELF(false));
  const std::string Missing = (Directory / "absent-closed.elf").string();
  for (bool Enabled : {false, true}) {
    SCOPED_TRACE(Enabled);
    ASSERT_EXIT(
        {
          const int Status =
              exerciseFailedPhaseSink(Session, Input, Missing, false, Enabled);
          std::exit(Status);
        },
        ::testing::ExitedWithCode(0), "^phase-sink-restored\n$");
  }
}
#endif

#ifdef __linux__
TEST_F(SessionCAPITest, NativePhaseTraceFullStderrPreservesActualLoadContract) {
  const std::string Input = write("phase-full.elf", makeNativeELF(false));
  const std::string Missing = (Directory / "absent-full.elf").string();
  for (bool Enabled : {false, true}) {
    SCOPED_TRACE(Enabled);
    ASSERT_EXIT(
        {
          const int Status =
              exerciseFailedPhaseSink(Session, Input, Missing, true, Enabled);
          std::exit(Status);
        },
        ::testing::ExitedWithCode(0), "^phase-sink-restored\n$");
  }
}
#endif

TEST_F(SessionCAPITest, DisassemblyStatesHowEachInstructionMovesTheStack) {
  // Each row: its bytes, the stack pointer move "sp" (null when unknown) and
  // the register it is relative to, when not the stack pointer.
  struct Row {
    std::string_view Bytes;
    std::optional<int64_t> Move;
    std::string_view Base;
  };
  const Row Rows[] = {
      {"\x55", -8, {}},                       // push rbp
      {"\x48\x89\xe5", 0, {}},                // mov rbp, rsp
      {"\x48\x83\xe4\xf0", std::nullopt, {}}, // and rsp, -16
      {"\x48\x8d\x65\xe8", -0x18, "rbp"},     // lea rsp, [rbp - 0x18]
      {"\x48\x89\xec", 0, "rbp"},             // mov rsp, rbp
      {"\xc9", 8, "rbp"},                     // leave
      {"\x5c", std::nullopt, {}},             // pop rsp
      {std::string_view("\xe8\x00\x00\x00\x00", 5), -8, {}}, // call $+5
      {"\x48\x8d\x64\x24\x18", 0x18, {}}, // lea rsp, [rsp + 0x18]
      {"\xff\x14\x24", 0, {}},            // call qword ptr [rsp]
      {"\x9c", -8, {}},                   // pushfq
      {"\x9d", 8, {}},                    // popfq
      {"\x48\x01\xc4", std::nullopt, {}}, // add rsp, rax
      // ret 0x10: its pops belong to the transfer out of the function.
      {std::string_view("\xc2\x10\x00", 3), 0, {}},
  };
  std::string Code;
  for (const auto &R : Rows)
    Code += R.Bytes;
  const auto Input =
      write("stack-moves.elf", makeNativeELF(false, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Text = takeString(
      neverd_disasm_json_ex(Session, neverd_session_entry_addr(Session),
                            std::size(Rows), NEVERD_DISASM_STACK));
  auto Parsed = llvm::json::parse(Text);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
  const auto *Array = Parsed->getAsArray();
  ASSERT_TRUE(Array && Array->size() == std::size(Rows)) << Text;
  for (size_t I = 0; I < std::size(Rows); ++I) {
    const auto *Object = (*Array)[I].getAsObject();
    ASSERT_TRUE(Object && Object->get("sp")) << I << ": " << Text;
    EXPECT_EQ(Object->getInteger("sp"), Rows[I].Move) << I << ": " << Text;
    EXPECT_EQ(Object->getString("sp_base").value_or("").str(), Rows[I].Base)
        << I << ": " << Text;
    // Flow fields are not requested.
    EXPECT_FALSE(Object->get("flow")) << I << ": " << Text;
  }
}

TEST_F(SessionCAPITest, DisassemblyStatesTheMemoryEachInstructionReaches) {
  // Each row: its bytes and the reference it states, as an offset from the
  // next instruction or an absolute address, with its kind and, for a read
  // or write, the bytes it accesses.
  struct Row {
    std::string_view Bytes;
    std::optional<int64_t> Relative;
    std::optional<uint64_t> Absolute;
    std::string_view Kind;
    int64_t Size = 0;
  };
  using namespace std::string_view_literals;
  const Row Rows[] = {
      // mov rdi, qword ptr [rip + 0x100]
      {"\x48\x8b\x3d\x00\x01\x00\x00"sv, 0x100, {}, "read", 8},
      // mov dword ptr [rip + 0x200], eax
      {"\x89\x05\x00\x02\x00\x00"sv, 0x200, {}, "write", 4},
      // mov rax, qword ptr fs:[0x28]: an offset in a segment, not an address
      {"\x64\x48\x8b\x04\x25\x28\x00\x00\x00"sv, {}, {}, {}},
      // mov eax, dword ptr [0x404000]
      {"\x8b\x04\x25\x00\x40\x40\x00"sv, {}, 0x404000, "read", 4},
      // lea rax, [rip + 0x10]
      {"\x48\x8d\x05\x10\x00\x00\x00"sv, 0x10, {}, "offset"},
      // mov rax, qword ptr [rbx + 8]
      {"\x48\x8b\x43\x08"sv, {}, {}, {}},
      {"\xc3"sv, {}, {}, {}},
  };
  std::string Code;
  for (const auto &R : Rows)
    Code += R.Bytes;
  const auto Input =
      write("memory-refs.elf", makeNativeELF(false, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const uint64_t Entry = neverd_session_entry_addr(Session);
  const auto Text = takeString(neverd_disasm_json_ex(
      Session, Entry, std::size(Rows), NEVERD_DISASM_FLOW));
  auto Parsed = llvm::json::parse(Text);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
  const auto *Array = Parsed->getAsArray();
  ASSERT_TRUE(Array && Array->size() == std::size(Rows)) << Text;
  uint64_t Next = Entry;
  for (size_t I = 0; I < std::size(Rows); ++I) {
    Next += Rows[I].Bytes.size();
    const auto *Object = (*Array)[I].getAsObject();
    ASSERT_TRUE(Object) << I << ": " << Text;
    const auto *Refs = Object->getArray("refs");
    if (Rows[I].Kind.empty()) {
      EXPECT_TRUE(!Refs || Refs->empty()) << I << ": " << Text;
      continue;
    }
    ASSERT_TRUE(Refs && Refs->size() == 1) << I << ": " << Text;
    const auto *Ref = (*Refs)[0].getAsObject();
    ASSERT_TRUE(Ref) << I << ": " << Text;
    const uint64_t Expected =
        Rows[I].Absolute ? *Rows[I].Absolute : Next + *Rows[I].Relative;
    EXPECT_EQ(
        std::stoull(Ref->getString("to").value_or("0").str(), nullptr, 16),
        Expected)
        << I << ": " << Text;
    EXPECT_EQ(Ref->getString("kind").value_or("").str(), Rows[I].Kind)
        << I << ": " << Text;
    EXPECT_EQ(Ref->getInteger("size").value_or(0), Rows[I].Size)
        << I << ": " << Text;
  }
  // The function's direct references carry the same widths, as a fourth
  // element of a read or write.
  ASSERT_GE(neverd_session_discover_functions(Session), 1)
      << takeString(neverd_last_error(Session));
  const auto Page = takeString(neverd_code_refs_json(Session, Entry, 1));
  auto PageJson = llvm::json::parse(Page);
  ASSERT_TRUE(static_cast<bool>(PageJson)) << Page;
  const auto *PageRefs = PageJson->getAsObject()->getArray("refs");
  ASSERT_TRUE(PageRefs) << Page;
  size_t Accesses = 0;
  for (const auto &Value : *PageRefs) {
    const auto &Fields = *Value.getAsArray();
    const auto Kind = Fields[2].getAsString().value_or("");
    if (Kind != "read" && Kind != "write") {
      EXPECT_EQ(Fields.size(), 3u) << Page;
      continue;
    }
    ASSERT_EQ(Fields.size(), 4u) << Page;
    const uint64_t From =
        std::stoull(Fields[0].getAsString().value_or("0").str(), nullptr, 16);
    uint64_t At = Entry;
    for (const Row &R : Rows) {
      if (At == From)
        EXPECT_EQ(Fields[3].getAsInteger().value_or(0), R.Size) << Page;
      At += R.Bytes.size();
    }
    ++Accesses;
  }
  EXPECT_EQ(Accesses, 3u) << Page;
}

// main calls a, c and d; a calls b; b calls c: main at the entry, a at
// +0x10, b at +0x16, c at +0x1c and d at +0x22.
constexpr char CallChainBytes[] =
    "\xe8\x0b\x00\x00\x00"     // main+0x00: call a (main+0x10)
    "\xe8\x12\x00\x00\x00"     // main+0x05: call c (main+0x1c)
    "\xe8\x13\x00\x00\x00"     // main+0x0a: call d (main+0x22)
    "\xc3"                     // main+0x0f: ret
    "\xe8\x01\x00\x00\x00"     // a: call b (main+0x16)
    "\xc3"                     //
    "\xe8\x01\x00\x00\x00"     // b: call c
    "\xc3"                     //
    "\xb8\x07\x00\x00\x00\xc3" // c: mov eax, 7; ret
    "\xc3";                    // d: ret
// The bytes, NULs included, without the literal's terminator.
constexpr std::string_view CallChainCode(CallChainBytes,
                                         sizeof(CallChainBytes) - 1);
constexpr uint64_t CallChainOffsets[] = {0x0, 0x10, 0x16, 0x1c, 0x22};

TEST_F(SessionCAPITest, CallPathsFollowTheDirectReferencesBetweenFunctions) {
  const auto Input = write("call-paths.elf",
                           makeNativeELF(false, 0x400000, {}, CallChainCode));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  // The functions are stated rather than discovered: the graph, not
  // function discovery, is what this test is about.
  const uint64_t Main = neverd_session_entry_addr(Session);
  for (const uint64_t Offset : CallChainOffsets)
    if (neverd_func_find_by_addr(Session, Main + Offset) < 0)
      ASSERT_EQ(neverd_func_create(Session, Main + Offset), 0)
          << takeString(neverd_last_error(Session));
  const auto CandidatePattern = write(
      "call-candidate.pat", "E801000000C3 00 0000 0006 :0000 library_guess\n");
  ASSERT_EQ(neverd_apply_signature_file(Session, CandidatePattern.c_str()), 2);
  const auto Hex = [](uint64_t Address) {
    return "0x" + llvm::utohexstr(Address);
  };
  const std::string M = Hex(Main), A = Hex(Main + 0x10), B = Hex(Main + 0x16),
                    C = Hex(Main + 0x1c), D = Hex(Main + 0x22);
  const auto Query = [&](auto Function, const std::string &Options) {
    const auto Text = takeString(Function(Session, Options.c_str()));
    auto Parsed = llvm::json::parse(Text);
    EXPECT_TRUE(static_cast<bool>(Parsed)) << Options << " -> " << Text;
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      return llvm::json::Object();
    }
    return std::move(*Parsed->getAsObject());
  };
  const auto Strings = [](const llvm::json::Array *Array) {
    std::vector<std::string> Out;
    if (Array)
      for (const auto &Value : *Array)
        Out.push_back(Value.getAsString().value_or("").str());
    return Out;
  };
  const auto Paths = [&](const llvm::json::Object &Segment) {
    std::vector<std::vector<std::string>> Out;
    if (const auto *List = Segment.getArray("paths"))
      for (const auto &Path : *List)
        Out.push_back(Strings(Path.getAsArray()));
    return Out;
  };
  const auto FirstSegment = [](const llvm::json::Object &Reply) {
    const auto *Segments = Reply.getArray("segments");
    return Segments && !Segments->empty() && (*Segments)[0].getAsObject()
               ? *(*Segments)[0].getAsObject()
               : llvm::json::Object();
  };
  using Path = std::vector<std::string>;

  // Every path within the depth, shortest first.
  auto Reply = Query(neverd_call_paths_json,
                     "{\"waypoints\":[\"" + M + "\",\"" + C + "\"]}");
  auto Segment = FirstSegment(Reply);
  EXPECT_EQ(Segment.getInteger("shortest"), 1);
  EXPECT_EQ(Segment.getInteger("node_count"), 4);
  EXPECT_EQ(Paths(Segment), (std::vector<Path>{{M, C}, {M, A, B, C}}));
  EXPECT_EQ(Segment.getBoolean("complete"), true);
  EXPECT_EQ(Reply.getInteger("unconnected"), 0);

  // Only the shortest, and around an excluded function.
  Segment = FirstSegment(
      Query(neverd_call_paths_json, "{\"waypoints\":[\"" + M + "\",\"" + C +
                                        "\"],\"shortest_only\":true}"));
  EXPECT_EQ(Paths(Segment), (std::vector<Path>{{M, C}}));
  EXPECT_EQ(Segment.getInteger("node_count"), 2);
  Segment = FirstSegment(
      Query(neverd_call_paths_json, "{\"waypoints\":[\"" + M + "\",\"" + C +
                                        "\"],\"exclude\":[\"" + A + "\"]}"));
  EXPECT_EQ(Paths(Segment), (std::vector<Path>{{M, C}}));

  // Waypoints in order, segment by segment.
  Reply = Query(neverd_call_paths_json,
                "{\"waypoints\":[\"" + M + "\",\"" + B + "\",\"" + C + "\"]}");
  const auto *Segments = Reply.getArray("segments");
  ASSERT_TRUE(Segments && Segments->size() == 2);
  EXPECT_EQ(Paths(*(*Segments)[0].getAsObject()),
            (std::vector<Path>{{M, A, B}}));
  EXPECT_EQ(Paths(*(*Segments)[1].getAsObject()), (std::vector<Path>{{B, C}}));

  // Waypoints that connect only the other way round, and ones that do not.
  Segment = FirstSegment(Query(
      neverd_call_paths_json, "{\"waypoints\":[\"" + C + "\",\"" + A + "\"]}"));
  EXPECT_EQ(Segment.getBoolean("reversed"), true);
  EXPECT_EQ(Paths(Segment), (std::vector<Path>{{A, B, C}}));
  Reply = Query(neverd_call_paths_json,
                "{\"waypoints\":[\"" + C + "\",\"" + D + "\"]}");
  Segment = FirstSegment(Reply);
  EXPECT_EQ(Reply.getInteger("unconnected"), 1);
  EXPECT_TRUE(Segment.get("shortest") &&
              Segment.get("shortest")->kind() == llvm::json::Value::Null);
  EXPECT_TRUE(Paths(Segment).empty());

  // The callees to a depth, in the order that decompiles callees first.
  Reply = Query(neverd_call_tree_json, "{\"root\":\"" + M + "\"}");
  EXPECT_EQ(Reply.getBoolean("depth_limited"), true);
  std::vector<std::string> Listed;
  if (const auto *Nodes = Reply.getArray("nodes"))
    for (const auto &Node : *Nodes)
      Listed.push_back(
          Node.getAsObject()->getString("address").value_or("").str());
  EXPECT_EQ(Listed, (std::vector<std::string>{M, A, C, D}));
  Reply =
      Query(neverd_call_tree_json, "{\"root\":\"" + M + "\",\"max_depth\":2}");
  EXPECT_EQ(Reply.getBoolean("depth_limited"), false);
  EXPECT_EQ(Strings(Reply.getArray("bottom_up")),
            (std::vector<std::string>{C, B, A, D, M}));
  // Same-byte candidates for a and b cannot classify them as library code:
  // doing so would stop traversal at a and hide b from the default tree.
  Reply =
      Query(neverd_call_tree_json, "{\"root\":\"" + M + "\",\"max_depth\":2}");
  EXPECT_EQ(Strings(Reply.getArray("bottom_up")),
            (std::vector<std::string>{C, B, A, D, M}));
  ASSERT_NE(Reply.getArray("nodes"), nullptr);
  for (const auto &Node : *Reply.getArray("nodes"))
    EXPECT_FALSE(Node.getAsObject()->getBoolean("library").value_or(false));
  // And the callers.
  Reply = Query(neverd_call_tree_json, "{\"root\":\"" + C +
                                           "\",\"direction\":\"callers\","
                                           "\"max_depth\":2}");
  std::map<std::string, int64_t> Depths;
  if (const auto *Nodes = Reply.getArray("nodes"))
    for (const auto &Node : *Nodes)
      Depths[Node.getAsObject()->getString("address").value_or("").str()] =
          Node.getAsObject()->getInteger("depth").value_or(-1);
  EXPECT_EQ(Depths,
            (std::map<std::string, int64_t>{{C, 0}, {M, 1}, {B, 1}, {A, 2}}));
  EXPECT_FALSE(Reply.get("bottom_up"));

  // Malformed requests fail with a reason rather than an empty answer.
  for (const std::string Options :
       {"{\"waypoints\":[\"" + M + "\"]}",
        "{\"waypoints\":[\"" + M + "\",\"no_such_function\"]}",
        "{\"waypoints\":[\"" + M + "\",\"" + C + "\"],\"max_depth\":0}",
        "{\"waypoints\":[\"" + M + "\",\"" + C + "\"],\"surplus\":1}",
        std::string("[]")}) {
    EXPECT_EQ(neverd_call_paths_json(Session, Options.c_str()), nullptr)
        << Options;
    EXPECT_FALSE(takeString(neverd_last_error(Session)).empty()) << Options;
  }
  EXPECT_EQ(neverd_call_tree_json(Session, "{}"), nullptr);
  EXPECT_FALSE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(SessionCAPITest, DirectReferencesFollowAnUnsizedFunctionsJumps) {
  // test eax, eax; je +1; ret; call x; ret; x: ret.  The call lies past the
  // function's first return, where only the jump reaches it.
  constexpr char Bytes[] = "\x85\xc0\x74\x01\xc3\xe8\x01\x00\x00\x00\xc3\xc3";
  const auto Input =
      write("unsized-jumps.elf",
            makeNativeELF(false, 0x400000, {}, std::string_view(Bytes, 12)));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const uint64_t Entry = neverd_session_entry_addr(Session);
  for (const uint64_t Offset : {0x0, 0xb})
    if (neverd_func_find_by_addr(Session, Entry + Offset) < 0)
      ASSERT_EQ(neverd_func_create(Session, Entry + Offset), 0)
          << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_func_size(Session, neverd_func_find_by_addr(Session, Entry)),
            0);
  const auto Page = takeString(neverd_code_refs_json(Session, Entry, 1));
  auto Parsed = llvm::json::parse(Page);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Page;
  std::vector<std::string> Rows;
  for (const auto &Row : *Parsed->getAsObject()->getArray("refs")) {
    const auto &Fields = *Row.getAsArray();
    Rows.push_back(Fields[0].getAsString().value_or("").str() + " " +
                   Fields[1].getAsString().value_or("").str() + " " +
                   Fields[2].getAsString().value_or("").str());
  }
  const auto Hex = [](uint64_t Address) {
    return "0x" + llvm::utohexstr(Address);
  };
  EXPECT_EQ(Rows, (std::vector<std::string>{
                      Hex(Entry + 2) + " " + Hex(Entry + 5) + " cjump",
                      Hex(Entry + 5) + " " + Hex(Entry + 0xb) + " call"}))
      << Page;
}

TEST_F(SessionCAPITest, MaskedPartialRegisterWritesPreserveRealArguments) {
  // Both functions write DIL and complement EDI. Only the second function
  // returns a bit from the incoming upper bytes.
  constexpr char Code[] = "\x41\xbb\x49\x00\x00\x00\x44\x88\xdf\xf7\xd7"
                          "\x81\xe7\x01\x00\x00\x00\x89\xf8\xc3"
                          "\x41\xbb\x49\x00\x00\x00\x44\x88\xdf\xf7\xd7"
                          "\x81\xe7\x01\x01\x00\x00\x89\xf8\xc3";
  const auto Input = write(
      "partial.elf", makeNativeELF(false, 0x400000, {},
                                   std::string_view(Code, sizeof(Code) - 1)));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  for (bool High : {false, true}) {
    SCOPED_TRACE(High);
    const auto Address = Entry + (High ? (sizeof(Code) - 1) / 2 : 0);
    if (neverd_func_find_by_addr(Session, Address) < 0)
      ASSERT_EQ(neverd_func_create(Session, Address), 0);
    const auto Text = takeString(neverd_decompile(Session, Address));
    ASSERT_FALSE(Text.empty()) << takeString(neverd_last_error(Session));
    EXPECT_EQ(Text.find("arg0") != std::string::npos, High) << Text;
    EXPECT_EQ(Text.find("incoming register has no definition"),
              std::string::npos);
  }
}

TEST_F(SessionCAPITest, DecompileFunctionsWritesOneUnitOfTheSelection) {
  const auto Input = write("call-chain.elf",
                           makeNativeELF(false, 0x400000, {}, CallChainCode));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const uint64_t Main = neverd_session_entry_addr(Session);
  for (const uint64_t Offset : CallChainOffsets)
    if (neverd_func_find_by_addr(Session, Main + Offset) < 0)
      ASSERT_EQ(neverd_func_create(Session, Main + Offset), 0)
          << takeString(neverd_last_error(Session));
  const auto Name = [](uint64_t Address) {
    return "sub_" + llvm::utohexstr(Address);
  };
  // a and b: both defined, what b calls declared, the rest absent.
  const neverd_va_t Selected[] = {Main + 0x10, Main + 0x16};
  const auto Text = takeString(neverd_decompile_functions(
      Session, Input.c_str(), NEVERD_OUTPUT_C, Selected, 2));
  ASSERT_FALSE(Text.empty()) << takeString(neverd_last_error(Session));
  const auto Defines = [&](uint64_t Address) {
    for (llvm::StringRef Line : llvm::split(Text, '\n'))
      if (!Line.starts_with(" ") && !Line.starts_with("extern ") &&
          Line.contains(Name(Address) + "(") && Line.ends_with("{"))
        return true;
    return false;
  };
  EXPECT_TRUE(Defines(Main + 0x10)) << Text;
  EXPECT_TRUE(Defines(Main + 0x16)) << Text;
  EXPECT_FALSE(Defines(Main + 0x1c)) << Text;
  EXPECT_NE(Text.find("extern int64_t " + Name(Main + 0x1c)), std::string::npos)
      << Text;
  EXPECT_EQ(Text.find(Name(Main) + "("), std::string::npos) << Text;
  EXPECT_EQ(Text.find(Name(Main + 0x22) + "("), std::string::npos) << Text;

  // An empty selection, or one outside the image's code, fails.
  EXPECT_EQ(neverd_decompile_functions(Session, Input.c_str(), NEVERD_OUTPUT_C,
                                       Selected, 0),
            nullptr);
  const neverd_va_t Outside[] = {0x10};
  EXPECT_EQ(neverd_decompile_functions(Session, Input.c_str(), NEVERD_OUTPUT_C,
                                       Outside, 1),
            nullptr);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("no native code"),
            std::string::npos);
}

// main calls stale and keep; stale returns the return address its own call
// of keep left below the stack pointer: main at the entry, stale at +0xb and
// keep at +0x1e.
constexpr char StaleSlotBytes[] =
    "\xe8\x06\x00\x00\x00"      // main+0x00: call stale
    "\xe8\x14\x00\x00\x00"      // main+0x05: call keep
    "\xc3"                      // main+0x0a: ret
    "\x48\x83\xec\x08"          // stale: sub rsp, 8
    "\xe8\x0a\x00\x00\x00"      //        call keep
    "\x48\x8b\x44\x24\xf8"      //        mov rax, [rsp-8]
    "\x48\x83\xc4\x08"          //        add rsp, 8
    "\xc3"                      //        ret
    "\xb8\x07\x00\x00\x00\xc3"; // keep: mov eax, 7; ret
constexpr std::string_view StaleSlotCode(StaleSlotBytes,
                                         sizeof(StaleSlotBytes) - 1);

TEST_F(SessionCAPITest,
       DecompileFunctionsDistinguishesLocalAndIncomingCallSlots) {
  for (bool LocalFrame : {true, false}) {
    SCOPED_TRACE(LocalFrame);
    std::string Code(StaleSlotCode);
    if (!LocalFrame) {
      // add rsp,16; ...; sub rsp,16. The CALL now writes above the entry SP,
      // outside the local frame an ordinary source function can represent.
      Code[0xd] = char(0xc4);
      Code[0xe] = 0x10;
      Code[0x1b] = char(0xec);
      Code[0x1c] = 0x10;
    }
    const auto Input = write(LocalFrame ? "proven-slot.elf" : "stale-slot.elf",
                             makeNativeELF(false, 0x400000, {}, Code));
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
        << takeString(neverd_last_error(Session));
    const uint64_t Main = neverd_session_entry_addr(Session);
    const uint64_t Stale = Main + 0xb, Keep = Main + 0x1e;
    for (const uint64_t Entry : {Main, Stale, Keep})
      if (neverd_func_find_by_addr(Session, Entry) < 0)
        ASSERT_EQ(neverd_func_create(Session, Entry), 0)
            << takeString(neverd_last_error(Session));
    const auto Name = [](uint64_t Address) {
      return "sub_" + llvm::utohexstr(Address);
    };
    const neverd_va_t Selected[] = {Stale, Keep};
    const auto Text = takeString(neverd_decompile_functions(
        Session, Input.c_str(), NEVERD_OUTPUT_C, Selected, 2));
    ASSERT_FALSE(Text.empty()) << takeString(neverd_last_error(Session));
    const auto Defines = [&](uint64_t Address) {
      for (llvm::StringRef Line : llvm::split(Text, '\n'))
        if (!Line.starts_with(" ") && !Line.starts_with("extern ") &&
            Line.contains(Name(Address) + "(") && Line.ends_with("{"))
          return true;
      return false;
    };
    EXPECT_TRUE(Defines(Keep)) << Text;
    const auto Single = takeString(neverd_decompile(Session, Stale));
    if (LocalFrame) {
      // A fixed local CALL slot has an explicit source-frame write. Both
      // selection routes retain its exact original continuation address.
      EXPECT_TRUE(Defines(Stale)) << Text;
      EXPECT_EQ(Text.find("neverd.not-decompiled"), std::string::npos) << Text;
      const auto Continuation = "0x" + llvm::utohexstr(Main + 0x14);
      EXPECT_NE(Text.find(Continuation), std::string::npos) << Text;
      EXPECT_NE(Single.find(Continuation), std::string::npos) << Single;
    } else {
      // An incoming-frame write is not an ordinary local. The selected unit
      // names the refusal while keeping the unrelated valid function.
      EXPECT_EQ(Text.rfind("/* neverd.not-decompiled: " + Name(Stale) +
                               " at 0x" + llvm::utohexstr(Stale) +
                               ": med-ir-failed",
                           0),
                0u)
          << Text;
      EXPECT_NE(Text.find("physical CALL return slot"), std::string::npos)
          << Text;
      EXPECT_FALSE(Defines(Stale)) << Text;
      EXPECT_TRUE(Single.empty()) << Single;
      EXPECT_NE(takeString(neverd_last_error(Session))
                    .find("physical CALL return slot"),
                std::string::npos);
    }
  }
}

// main calls taker and keep; taker returns the address inside main's first
// call, code no lifted function owns: main at the entry, taker at +0xb and
// keep at +0x13.
constexpr char MidCodeAddressBytes[] =
    "\xe8\x06\x00\x00\x00"         // main+0x00: call taker
    "\xe8\x09\x00\x00\x00"         // main+0x05: call keep
    "\xc3"                         // main+0x0a: ret
    "\x48\x8d\x05\xef\xff\xff\xff" // taker: lea rax, [main+1]
    "\xc3"                         //        ret
    "\xb8\x07\x00\x00\x00\xc3";    // keep: mov eax, 7; ret
constexpr std::string_view MidCodeAddressCode(MidCodeAddressBytes,
                                              sizeof(MidCodeAddressBytes) - 1);

TEST_F(SessionCAPITest, LiftModuleNamesTheFunctionsItLeavesOut) {
  const auto Input =
      write("lift-left-out.elf",
            makeNativeELF(false, 0x400000, {}, MidCodeAddressCode));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const uint64_t Main = neverd_session_entry_addr(Session);
  const uint64_t Taker = Main + 0xb, Keep = Main + 0x13;
  for (const uint64_t Entry : {Main, Taker, Keep})
    if (neverd_func_find_by_addr(Session, Entry) < 0)
      ASSERT_EQ(neverd_func_create(Session, Entry), 0)
          << takeString(neverd_last_error(Session));
  const auto Name = [](uint64_t Address) {
    return "sub_" + llvm::utohexstr(Address);
  };
  // The module declares the body LLVM emission refuses and names it at its
  // head, with why, and lifts the others.
  const auto IR =
      takeString(neverd_lift_module(Session, Input.c_str(), /*NoOpt=*/1, 0));
  ASSERT_FALSE(IR.empty()) << takeString(neverd_last_error(Session));
  EXPECT_EQ(IR.rfind("; neverd.not-lifted: " + Name(Taker) + " at 0x" +
                         llvm::utohexstr(Taker) + ": llvm-emission-failed",
                     0),
            0u)
      << IR;
  EXPECT_NE(IR.find("no unique lifted code identity"), std::string::npos) << IR;
  const auto Defines = [&](uint64_t Address) {
    for (llvm::StringRef Line : llvm::split(IR, '\n'))
      if (Line.starts_with("define") &&
          Line.contains("@" + Name(Address) + "("))
        return true;
    return false;
  };
  EXPECT_TRUE(Defines(Main)) << IR;
  EXPECT_TRUE(Defines(Keep)) << IR;
  EXPECT_FALSE(Defines(Taker)) << IR;
}

// main calls stale and keep. stale adjusts RSP by an unconstrained input, so
// its CALL slot may overlap the fixed read below its saved frame. main is at
// the entry, stale at +0xb and keep at +0x20.
constexpr char UnboundedSlotBytes[] =
    "\xe8\x06\x00\x00\x00"      // main+0x00: call stale
    "\xe8\x16\x00\x00\x00"      // main+0x05: call keep
    "\xc3"                      // main+0x0a: ret
    "\x53"                      // stale: push rbx
    "\x48\x89\xe3"              //        mov rbx, rsp
    "\x48\x29\xfc"              //        sub rsp, rdi
    "\xe8\x09\x00\x00\x00"      //        call keep
    "\x48\x8b\x43\xf8"          //        mov rax, [rbx-8]
    "\x48\x89\xdc"              //        mov rsp, rbx
    "\x5b"                      //        pop rbx
    "\xc3"                      //        ret
    "\xb8\x07\x00\x00\x00\xc3"; // keep: mov eax, 7; ret
constexpr std::string_view UnboundedSlotCode(UnboundedSlotBytes,
                                             sizeof(UnboundedSlotBytes) - 1);

TEST_F(SessionCAPITest, DecompileFunctionsNamesARefusedUnboundedCallSlot) {
  const auto Input =
      write("unbounded-slot.elf",
            makeNativeELF(false, 0x400000, {}, UnboundedSlotCode));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const uint64_t Main = neverd_session_entry_addr(Session);
  const uint64_t Stale = Main + 0xb, Keep = Main + 0x20;
  for (const uint64_t Entry : {Main, Stale, Keep})
    if (neverd_func_find_by_addr(Session, Entry) < 0)
      ASSERT_EQ(neverd_func_create(Session, Entry), 0)
          << takeString(neverd_last_error(Session));
  const auto Name = [](uint64_t Address) {
    return "sub_" + llvm::utohexstr(Address);
  };
  // The unit names the refused function at its head and defines the other,
  // as the whole program does.
  const neverd_va_t Selected[] = {Stale, Keep};
  const auto Text = takeString(neverd_decompile_functions(
      Session, Input.c_str(), NEVERD_OUTPUT_C, Selected, 2));
  ASSERT_FALSE(Text.empty()) << takeString(neverd_last_error(Session));
  EXPECT_EQ(Text.rfind("/* neverd.not-decompiled: " + Name(Stale) + " at 0x" +
                           llvm::utohexstr(Stale) + ": med-ir-failed",
                       0),
            0u)
      << Text;
  EXPECT_NE(Text.find("physical CALL return slot"), std::string::npos) << Text;
  const auto Defines = [&](uint64_t Address) {
    for (llvm::StringRef Line : llvm::split(Text, '\n'))
      if (!Line.starts_with(" ") && !Line.starts_with("extern ") &&
          Line.contains(Name(Address) + "(") && Line.ends_with("{"))
        return true;
    return false;
  };
  EXPECT_TRUE(Defines(Keep)) << Text;
  EXPECT_FALSE(Defines(Stale)) << Text;
  // Asking for that function alone fails with the reason.
  EXPECT_TRUE(takeString(neverd_decompile(Session, Stale)).empty());
  EXPECT_NE(
      takeString(neverd_last_error(Session)).find("physical CALL return slot"),
      std::string::npos);
}

TEST_F(SessionCAPITest, LowViewsSurviveARefusedSourceFrame) {
  const auto Input =
      write("low-after-refusal.elf",
            makeNativeELF(false, 0x400000, {}, UnboundedSlotCode));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Main = neverd_session_entry_addr(Session);
  const auto Entry = Main + 0xb;
  for (const auto Address : {Main, Entry, Main + 0x20}) {
    if (neverd_func_find_by_addr(Session, Address) < 0)
      ASSERT_EQ(neverd_func_create(Session, Address), 0);
  }

  const auto Graph = takeString(neverd_cfg_json(Session, Entry));
  ASSERT_NE(Graph, "{}");
  auto &State = *neverd::sdk::toSession(Session);
  const auto *Low = State.findLowFunc(Entry);
  ASSERT_NE(Low, nullptr);
  const auto Text = takeString(neverd_ir_low(Session, Entry));
  const auto Page =
      takeString(neverd_ir_view_json(Session, Entry, "low", 0, 8));
  ASSERT_FALSE(Text.empty());
  ASSERT_FALSE(Page.empty());
  EXPECT_TRUE(State.PipeResult.MedIRDeferred);
  EXPECT_TRUE(takeString(neverd_decompile(Session, Entry)).empty());
  const auto Reason = takeString(neverd_last_error(Session));
  ASSERT_NE(Reason.find("physical CALL return slot"), std::string::npos);
  EXPECT_EQ(takeString(neverd_cfg_json(Session, Entry)), Graph);
  EXPECT_EQ(takeString(neverd_ir_low(Session, Entry)), Text);
  EXPECT_EQ(takeString(neverd_ir_view_json(Session, Entry, "low", 0, 8)), Page);
  EXPECT_EQ(State.findLowFunc(Entry), Low);
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
  EXPECT_TRUE(takeString(neverd_decompile(Session, Entry)).empty());
  EXPECT_EQ(takeString(neverd_last_error(Session)), Reason);

  // A source-first failure has no previously returned graph to fall back on.
  ASSERT_EQ(neverd_forget_function_analysis(Session, Entry), 1);
  ASSERT_TRUE(takeString(neverd_decompile(Session, Entry)).empty());
  EXPECT_EQ(takeString(neverd_ir_low(Session, Entry)), Text);
  EXPECT_EQ(takeString(neverd_cfg_json(Session, Entry)), Graph);
  EXPECT_EQ(neverd_prepare_function_view(Session, Entry, "med"), 0);
  EXPECT_NE(
      takeString(neverd_last_error(Session)).find("physical CALL return slot"),
      std::string::npos);
}

// The code a data executable's entry runs, and where it and the data start.
constexpr uint64_t DataELFBase = 0x400000;
constexpr uint64_t DataELFEntry = DataELFBase + 0xb0;
constexpr uint64_t DataELFData = DataELFBase + 0x1000;

// An x86-64 executable whose code segment runs \p Code (by default a
// return) and whose separate data segment is read-only unless Writable.
std::string makeDataELF(std::string_view Data,
                        std::string_view Code = std::string_view("\xc3", 1),
                        bool Writable = false) {
  using ELF = llvm::object::ELF64LE;
  using namespace llvm::ELF;
  constexpr uint64_t Base = DataELFBase;
  const size_t CodeOffset = sizeof(ELF::Ehdr) + 2 * sizeof(ELF::Phdr);
  static_assert(DataELFEntry - DataELFBase ==
                sizeof(ELF::Ehdr) + 2 * sizeof(ELF::Phdr));
  const size_t DataOffset = 0x1000;
  std::string Bytes(DataOffset + Data.size(), '\0');
  ELF::Ehdr Header{};
  std::memcpy(Header.e_ident, ElfMagic, sizeof(ElfMagic) - 1);
  Header.e_ident[EI_CLASS] = ELFCLASS64;
  Header.e_ident[EI_DATA] = ELFDATA2LSB;
  Header.e_ident[EI_VERSION] = EV_CURRENT;
  Header.e_type = ET_EXEC;
  Header.e_machine = EM_X86_64;
  Header.e_version = EV_CURRENT;
  Header.e_entry = Base + CodeOffset;
  Header.e_phoff = sizeof(ELF::Ehdr);
  Header.e_ehsize = sizeof(ELF::Ehdr);
  Header.e_phentsize = sizeof(ELF::Phdr);
  Header.e_phnum = 2;
  Header.e_shentsize = sizeof(ELF::Shdr);
  ELF::Phdr Segments[2]{};
  Segments[0].p_type = PT_LOAD;
  Segments[0].p_flags = PF_R | PF_X;
  Segments[0].p_vaddr = Base;
  Segments[0].p_paddr = Base;
  Segments[0].p_filesz = CodeOffset + Code.size();
  Segments[0].p_memsz = CodeOffset + Code.size();
  Segments[0].p_align = 0x1000;
  Segments[1].p_type = PT_LOAD;
  Segments[1].p_flags = PF_R | (Writable ? PF_W : 0);
  Segments[1].p_offset = DataOffset;
  Segments[1].p_vaddr = Base + DataOffset;
  Segments[1].p_paddr = Base + DataOffset;
  Segments[1].p_filesz = Data.size();
  Segments[1].p_memsz = Data.size();
  Segments[1].p_align = 0x1000;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  std::memcpy(Bytes.data() + sizeof(Header), Segments, sizeof(Segments));
  Bytes.replace(CodeOffset, Code.size(), Code);
  Bytes.replace(DataOffset, Data.size(), Data);
  return Bytes;
}

TEST_F(SessionCAPITest, StringReferencesReadTextFromTheReferencedCharacter) {
  // "hello world" and UTF-8 "\u4e2d\u6587\u5b57\u7b26", each terminated.
  constexpr char Data[] = "hello world\0"
                          "\xe4\xb8\xad\xe6\x96\x87\xe5\xad\x97\xe7\xac\xa6";
  // lea rdi/rsi/rdx/rcx, [rip + d] to bytes 0, 6, 9 and 13, then ret.
  std::string Code;
  const std::pair<uint8_t, uint64_t> Leas[] = {
      {0x3d, 0}, {0x35, 6}, {0x15, 9}, {0x0d, 13}};
  for (const auto &[ModRM, Offset] : Leas) {
    const uint64_t Next = DataELFEntry + Code.size() + 7;
    const auto Displacement =
        static_cast<uint32_t>(DataELFData + Offset - Next);
    Code += "\x48\x8d";
    Code += static_cast<char>(ModRM);
    for (unsigned I = 0; I < 4; ++I)
      Code += static_cast<char>(Displacement >> (8 * I));
  }
  Code += '\xc3';
  const auto Input =
      write("string-refs.elf",
            makeDataELF(std::string_view(Data, sizeof(Data)), Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  // The image has no symbols; the detector lists the entry's function.
  ASSERT_GE(neverd_session_discover_functions(Session), 1)
      << takeString(neverd_last_error(Session));
  // Rows as (from, to, string, text offset).
  const auto rows = [&](const char *Options) {
    std::vector<std::tuple<uint64_t, uint64_t, uint64_t, int64_t>> Rows;
    const auto Text =
        takeString(neverd_string_refs_json(Session, Options, 0, 16));
    auto Parsed = llvm::json::parse(Text);
    EXPECT_TRUE(static_cast<bool>(Parsed)) << Text;
    if (!Parsed)
      return Rows;
    const auto *Refs = Parsed->getAsObject()->getArray("refs");
    for (const auto &Ref : *Refs) {
      const auto &Row = *Ref.getAsArray();
      const auto address = [&](size_t I) {
        return std::stoull(Row[I].getAsString()->str(), nullptr, 16);
      };
      EXPECT_EQ(Row[4].getAsString()->str(), "offset") << Text;
      EXPECT_TRUE(Row[5].getAsNull()) << Text;
      Rows.emplace_back(address(0), address(1), address(2),
                        *Row[3].getAsInteger());
    }
    return Rows;
  };
  // "world" is long enough on its own, and the reference into "\u4e2d" reads
  // from the next character, three UTF-8 bytes into the string's text:
  // "\u6587\u5b57\u7b26" fills six columns.  "ld" fills two, under the
  // default four.
  using Row = std::tuple<uint64_t, uint64_t, uint64_t, int64_t>;
  const std::vector<Row> Default{
      {DataELFEntry, DataELFData, DataELFData, 0},
      {DataELFEntry + 7, DataELFData + 6, DataELFData, 6},
      {DataELFEntry + 21, DataELFData + 13, DataELFData + 12, 3}};
  EXPECT_EQ(rows(nullptr), Default);
  // Seven columns leave "world" (five) and the ideographs (six) out.
  EXPECT_EQ(rows(R"({"min_length":7})"), (std::vector<Row>{Default[0]}));
  EXPECT_EQ(neverd_string_refs_json(Session, R"({"preferred":"utf-8"})", 0, 16),
            nullptr);
}

TEST_F(SessionCAPITest, ComputedStringReferencesFollowAgreedNativePaths) {
  struct Case {
    const char *Name;
    std::vector<uint32_t> Words;
    std::vector<std::pair<unsigned, unsigned>> Reads;
    unsigned OtherEntry = 0;
    bool Unsized = false;
    unsigned EntryIndex = 0;
  };
  // Code starts in page 0x400000; the text is at 0x401021. ADRP x9
  // and ADD x10, x9, #0x21 are separate instructions, never relocations.
  constexpr uint32_t Page = 0xb0000009, Add = 0x9100852a;
  constexpr uint32_t Nop = 0xd503201f, Ret = 0xd65f03c0;
  constexpr uint32_t Read = 0xf9400141; // ldr x1, [x10]
  std::vector<Case> Cases{
      {"separated",
       {Page, Nop, Add, Nop, Read, 0x3dc00142, Ret},
       {{4, 8}, {5, 16}}}, // ldr q2, [x10]
      {"same-join",
       {Page, Add, 0xb4000060, Nop, 0x14000001, Read, Ret},
       {{5, 8}}},
      {"conflicting-join",
       {Page, Add, 0xb4000060, 0xaa0103ea, 0x14000001, Read, Ret},
       {}},
      {"entry-bypass", {0xb4000060, Page, Add, Read, Ret}, {}},
      {"loop-invariant", {Page, Add, Read, 0xb5ffffe0, Ret}, {{2, 8}}},
      {"loop-changes", {Page, Add, Read, 0x9100054a, 0xb5ffffc0, Ret}, {}},
      {"call-clobber", {Page, Add, 0x94000040, Read, Ret}, {}},
      {"partial-write", {Page, Add, 0x2a0203ea, Read, Ret}, {}},
      {"loaded-value", {Page, Add, 0xf940016a, Read, Ret}, {}},
      {"unknown-jump", {Page, Add, 0xd61f0160, Read, Ret}, {}},
      {"unsupported", {Page, Add, 0xffffffff, Read, Ret}, {}},
      {"other-entry", {Page, Add, Read, Ret}, {}, 2},
      {"unsized-gap",
       {Page, 0x14000002, Nop, Add, Read, Ret},
       {{4, 8}},
       0,
       true},
      {"unsized-backward",
       {Add, Read, Ret, Page, 0x17fffffcu},
       {{1, 8}},
       0,
       true,
       3},
  };
  Case Long{"long-chain", {Page}, {{514, 8}}};
  Long.Words.insert(Long.Words.end(), 512, Nop);
  Long.Words.insert(Long.Words.end(), {Add, Read, Ret});
  Cases.push_back(std::move(Long));
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.Name);
    std::string Code;
    for (uint32_t Word : C.Words)
      for (unsigned Byte = 0; Byte < 4; ++Byte)
        Code += static_cast<char>(Word >> (Byte * 8));
    const std::string Data =
        std::string(0x21, '\0') + "independent viewport text" + '\0';
    std::string Image = makeDataELF(Data, Code);
    llvm::support::endian::write16le(Image.data() + 18, llvm::ELF::EM_AARCH64);
    const auto Input = write(std::string(C.Name) + ".elf", Image);
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Session);
    const auto Entry = DataELFEntry + 4 * C.EntryIndex;
    State.Img.Entry = Entry;
    State.Img.Symbols = {
        neverd::Symbol::makeFunc(Entry, C.Unsized ? 0 : Code.size())};
    if (C.OtherEntry)
      State.Img.Symbols.push_back(neverd::Symbol::makeFunc(
          DataELFEntry + 4 * C.OtherEntry, Code.size() - 4 * C.OtherEntry));
    neverd::sdk::SessionTestAccess::resetFunctions(State);
    ASSERT_FALSE(State.PipeRan);
    std::vector<std::pair<uint64_t, unsigned>> Expected;
    for (const auto &[Index, Width] : C.Reads)
      Expected.emplace_back(DataELFEntry + 4 * Index, Width);
    for (unsigned Repeat = 0; Repeat != 2; ++Repeat) {
      const auto Text = takeString(neverd_code_refs_json(Session, Entry, 1));
      auto Parsed = llvm::json::parse(Text);
      ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
      const auto *Rows = Parsed->getAsObject()->getArray("refs");
      ASSERT_TRUE(Rows) << Text;
      std::vector<std::pair<uint64_t, unsigned>> Actual;
      for (const auto &Value : *Rows) {
        const auto &Row = *Value.getAsArray();
        if (Row[2].getAsString() != "read")
          continue;
        ASSERT_EQ(Row.size(), 4u) << Text;
        EXPECT_EQ(std::stoull(Row[1].getAsString()->str(), nullptr, 16),
                  DataELFData + 0x21)
            << Text;
        Actual.emplace_back(
            std::stoull(Row[0].getAsString()->str(), nullptr, 16),
            *Row[3].getAsInteger());
      }
      EXPECT_EQ(Actual, Expected) << Text;
      const auto Strings =
          takeString(neverd_string_refs_json(Session, nullptr, Entry, 1));
      auto StringPage = llvm::json::parse(Strings);
      ASSERT_TRUE(static_cast<bool>(StringPage)) << Strings;
      const auto *StringRows = StringPage->getAsObject()->getArray("refs");
      ASSERT_TRUE(StringRows) << Strings;
      size_t StringReads = 0;
      for (size_t I = 0; I < StringRows->size(); ++I) {
        const auto &Row = *(*StringRows)[I].getAsArray();
        if (Row[4].getAsString() != "read")
          continue;
        ++StringReads;
        EXPECT_EQ(std::stoull(Row[2].getAsString()->str(), nullptr, 16),
                  DataELFData + 0x21)
            << Strings;
      }
      EXPECT_EQ(StringReads, Expected.size()) << Strings;
      EXPECT_FALSE(State.PipeRan);
    }
  }
}

TEST_F(SessionCAPITest, MaterializedAddressesRetainXrefsAcrossLaterClobbers) {
  for (unsigned Variant = 0; Variant < 3; ++Variant) {
    SCOPED_TRACE(Variant);
    // The first form builds page+0x21 before a call that invalidates x10.
    // The second can bypass ADRP; the third makes the same integer entirely
    // with scalar moves. Neither one establishes the address materialization.
    const std::vector<uint32_t> Words =
        Variant == 0 ? std::vector<uint32_t>{0xb0000009, 0xd503201f, 0x9100852a,
                                             0x94000040, 0xf9400141, 0xd65f03c0}
        : Variant == 1 ? std::vector<uint32_t>{0xb4000040, 0xb0000009,
                                               0x9100852a, 0xd65f03c0}
                       : std::vector<uint32_t>{0xd2820009, 0xf2a00809,
                                               0x9100852a, 0xd65f03c0};
    std::string Code;
    for (uint32_t Word : Words)
      for (unsigned Byte = 0; Byte < 4; ++Byte)
        Code += static_cast<char>(Word >> (Byte * 8));
    std::string Image = makeDataELF(
        std::string(0x21, '\0') + "independent offset text" + '\0', Code);
    llvm::support::endian::write16le(Image.data() + 18, llvm::ELF::EM_AARCH64);
    const auto Input = write("formed-address.elf", Image);
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Session);
    State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, Code.size())};
    neverd::sdk::SessionTestAccess::resetFunctions(State);
    const auto Text =
        takeString(neverd_string_refs_json(Session, nullptr, 0, 1));
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
    const auto *Rows = Parsed->getAsObject()->getArray("refs");
    ASSERT_TRUE(Rows);
    ASSERT_EQ(Rows->size(), Variant == 0 ? 1u : 0u) << Text;
    if (Variant == 0) {
      const auto &Row = *(*Rows)[0].getAsArray();
      EXPECT_EQ(std::stoull(Row[0].getAsString()->str(), nullptr, 16),
                DataELFEntry + 8);
      EXPECT_EQ(std::stoull(Row[1].getAsString()->str(), nullptr, 16),
                DataELFData + 0x21);
      EXPECT_EQ(Row[4].getAsString(), "offset");
    }
    EXPECT_FALSE(State.PipeRan);
    // A recovered listing page must retain the same function-level facts,
    // even when the page starts after the address-producing predecessor.
    const auto Disassembly = takeString(neverd_function_disasm_json(
        Session, DataELFEntry, DataELFEntry + 8, 1, NEVERD_DISASM_FLOW));
    auto Page = llvm::json::parse(Disassembly);
    ASSERT_TRUE(static_cast<bool>(Page)) << Disassembly;
    const auto *Instructions = Page->getAsObject()->getArray("instructions");
    ASSERT_TRUE(Instructions) << Disassembly;
    ASSERT_EQ(Instructions->size(), 1u) << Disassembly;
    const auto *Refs = (*Instructions)[0].getAsObject()->getArray("refs");
    unsigned Offsets = 0;
    if (Refs)
      for (const auto &Value : *Refs) {
        const auto &Ref = *Value.getAsObject();
        if (Ref.getString("kind") == "offset" &&
            std::stoull(Ref.getString("to")->str(), nullptr, 16) ==
                DataELFData + 0x21)
          ++Offsets;
      }
    EXPECT_EQ(Offsets, Variant == 0 ? 1u : 0u) << Disassembly;
    ASSERT_FALSE(takeString(neverd_function_disasm_json(Session, DataELFEntry,
                                                        DataELFEntry, 2,
                                                        NEVERD_DISASM_FLOW))
                     .empty());
    EXPECT_EQ(takeString(neverd_function_disasm_json(Session, DataELFEntry,
                                                     DataELFEntry + 8, 1,
                                                     NEVERD_DISASM_FLOW)),
              Disassembly);
  }
}

TEST_F(SessionCAPITest,
       ComputedStringReferencesRespectX64RegisterAndSegmentState) {
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    SCOPED_TRACE(Variant);
    // lea r10, [rip+text]; mov r11, r10; nop; optional mov r11d, edi;
    // mov rax, [r11] (optionally FS-relative); ret.
    std::string Code("\x4c\x8d\x15", 3);
    const uint32_t Delta = DataELFData - (DataELFEntry + 7);
    for (unsigned Byte = 0; Byte < 4; ++Byte)
      Code += static_cast<char>(Delta >> (Byte * 8));
    Code += std::string("\x4d\x89\xd3\x90", 4);
    if (Variant == 1)
      Code += std::string("\x41\x89\xfb", 3);
    const auto ReadAddress = DataELFEntry + Code.size();
    if (Variant == 2)
      Code += '\x64';
    Code += std::string("\x49\x8b\x03\xc3", 4);
    const auto Input =
        write("computed-x64.elf",
              makeDataELF(std::string("independent text\0", 17), Code));
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Session);
    State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, Code.size())};
    if (Variant == 3)
      State.Img.Symbols.push_back(neverd::Symbol::makeFunc(
          DataELFEntry + 8, Code.size() - 8)); // inside the first MOV encoding
    neverd::sdk::SessionTestAccess::resetFunctions(State);
    const auto Text =
        takeString(neverd_code_refs_json(Session, DataELFEntry, 1));
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
    const auto *Rows = Parsed->getAsObject()->getArray("refs");
    ASSERT_TRUE(Rows) << Text;
    unsigned Reads = 0;
    for (const auto &Value : *Rows) {
      const auto &Row = *Value.getAsArray();
      if (Row[2].getAsString() != "read")
        continue;
      ++Reads;
      EXPECT_EQ(std::stoull(Row[0].getAsString()->str(), nullptr, 16),
                ReadAddress);
      EXPECT_EQ(std::stoull(Row[1].getAsString()->str(), nullptr, 16),
                DataELFData);
      EXPECT_EQ(Row[3].getAsInteger(), 8);
    }
    EXPECT_EQ(Reads, Variant == 0 ? 1u : 0u) << Text;
    const auto Strings =
        takeString(neverd_string_refs_json(Session, nullptr, DataELFEntry, 1));
    auto StringPage = llvm::json::parse(Strings);
    ASSERT_TRUE(static_cast<bool>(StringPage)) << Strings;
    const auto *StringRows = StringPage->getAsObject()->getArray("refs");
    ASSERT_TRUE(StringRows) << Strings;
    unsigned StringReads = 0;
    for (const auto &Value : *StringRows) {
      const auto &Row = *Value.getAsArray();
      if (Row[4].getAsString() != "read")
        continue;
      ++StringReads;
      EXPECT_EQ(std::stoull(Row[0].getAsString()->str(), nullptr, 16),
                ReadAddress);
      EXPECT_EQ(std::stoull(Row[2].getAsString()->str(), nullptr, 16),
                DataELFData);
    }
    EXPECT_EQ(StringReads, Reads);
    EXPECT_FALSE(State.PipeRan);
    const auto Recovered = takeString(neverd_function_disasm_json(
        Session, DataELFEntry, ReadAddress, 1, NEVERD_DISASM_FLOW));
    auto RecoveredPage = llvm::json::parse(Recovered);
    ASSERT_TRUE(static_cast<bool>(RecoveredPage)) << Recovered;
    const auto *Instructions =
        RecoveredPage->getAsObject()->getArray("instructions");
    ASSERT_TRUE(Instructions) << Recovered;
    ASSERT_EQ(Instructions->size(), 1u) << Recovered;
    const auto *Refs = (*Instructions)[0].getAsObject()->getArray("refs");
    unsigned RecoveredReads = 0;
    if (Refs)
      for (const auto &Value : *Refs) {
        const auto &Ref = *Value.getAsObject();
        if (Ref.getString("kind") == "read") {
          ++RecoveredReads;
          EXPECT_EQ(Ref.getInteger("size"), 8);
          EXPECT_EQ(std::stoull(Ref.getString("to")->str(), nullptr, 16),
                    DataELFData);
        }
      }
    EXPECT_EQ(RecoveredReads, Reads) << Recovered;
  }
}

TEST_F(SessionCAPITest, ComputedStringReferencesForgetUndefinedX64Results) {
  for (unsigned Variant = 0; Variant < 8; ++Variant) {
    SCOPED_TRACE(Variant);
    // lea r10, [rip+text]; mov eax,0; test eax,eax;
    // optional bt eax,0 (SF becomes architecturally undefined), a shift
    // that preserves/defines SF, or a TEST that replaces the arbitrary SF;
    // sets dl/dh; movzx edx,dl/dh; add r10,rdx; mov rax,[r10]; ret.
    // The incoming RDX is unknown. Reading only the written byte can be
    // exact; omitting MOVZX must not invent the preserved bytes.
    std::string Code("\x4c\x8d\x15", 3);
    const uint32_t Delta = DataELFData - (DataELFEntry + 7);
    for (unsigned Byte = 0; Byte < 4; ++Byte)
      Code += static_cast<char>(Delta >> (Byte * 8));
    Code += Variant == 7 ? std::string("\xb8\x00\x00\x00\x80\x85\xc0", 7)
                         : std::string("\xb8\x00\x00\x00\x00\x85\xc0", 7);
    if (Variant == 1 || Variant == 4)
      Code += std::string("\x0f\xba\xe0\x00", 4);
    if (Variant == 2)
      Code += std::string("\xc1\xe0\x00", 3);
    if (Variant == 3)
      Code += std::string("\xc1\xe0\x01", 3);
    if (Variant == 4)
      Code += std::string("\x85\xc0", 2);
    Code += Variant == 6 ? std::string("\x0f\x98\xc6", 3)
                         : std::string("\x0f\x98\xc2", 3);
    if (Variant != 5)
      Code += Variant == 6 ? std::string("\x0f\xb6\xd6", 3)
                           : std::string("\x0f\xb6\xd2", 3);
    Code += std::string("\x49\x01\xd2", 3);
    const uint64_t ReadAddress = DataELFEntry + Code.size();
    Code += std::string("\x49\x8b\x02\xc3", 4);
    const auto Input =
        write("undefined-reference.elf",
              makeDataELF(std::string("arbitrary sign text\0", 20), Code));
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Session);
    State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, Code.size())};
    neverd::sdk::SessionTestAccess::resetFunctions(State);
    const auto Text =
        takeString(neverd_code_refs_json(Session, DataELFEntry, 1));
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
    const auto *Rows = Parsed->getAsObject()->getArray("refs");
    ASSERT_TRUE(Rows) << Text;
    unsigned Reads = 0;
    for (const auto &Value : *Rows) {
      const auto &Row = *Value.getAsArray();
      if (Row[2].getAsString() != "read")
        continue;
      ++Reads;
      EXPECT_EQ(std::stoull(Row[0].getAsString()->str(), nullptr, 16),
                ReadAddress);
      EXPECT_EQ(std::stoull(Row[1].getAsString()->str(), nullptr, 16),
                DataELFData + (Variant == 7 ? 1 : 0));
      EXPECT_EQ(Row[3].getAsInteger(), 8);
    }
    EXPECT_EQ(Reads, Variant == 1 || Variant == 5 ? 0u : 1u) << Text;
    EXPECT_FALSE(State.PipeRan);
  }
}

TEST_F(SessionCAPITest,
       ComputedStringReferencesRespectExceptionAndPointerRoots) {
  for (unsigned Variant = 0; Variant < 13; ++Variant) {
    SCOPED_TRACE(Variant);
    std::string Code;
    for (uint32_t Word : {0xb0000009u, 0x9100852au, 0xf9400141u, 0xd65f03c0u})
      for (unsigned Byte = 0; Byte < 4; ++Byte)
        Code += static_cast<char>(Word >> (Byte * 8));
    const std::string Data =
        std::string(0x21, '\0') + "separate entry text" + '\0';
    std::string Image = makeDataELF(Data, Code);
    llvm::support::endian::write16le(Image.data() + 18, llvm::ELF::EM_AARCH64);
    const auto Input = write("exception-roots.elf", Image);
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Session);
    State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, Code.size())};
    if ((Variant >= 1 && Variant <= 8) || Variant >= 11) {
      neverd::ExceptionFunction F;
      F.CodeRange = {DataELFEntry, DataELFEntry + Code.size()};
      F.Encoding = neverd::ExceptionEncoding::DwarfFDE;
      auto &Provenance = F.establishDecodeProvenance();
      if (Variant >= 2 && Variant != 12) {
        F.Personality = neverd::ExceptionPersonality::GxxPersonalityV0;
        F.Itanium.emplace();
        neverd::ItaniumCallSite Site;
        Site.GuardedRange = {DataELFEntry, DataELFEntry + 8};
        Site.LandingPadVA = DataELFEntry + (Variant == 3    ? 8
                                            : Variant == 11 ? 4
                                                            : 12);
        F.Itanium->CallSites.push_back(Site);
      }
      if (Variant == 4) {
        F.Personality = neverd::ExceptionPersonality::Unknown;
        Provenance.Language.ParseStatus = neverd::ExceptionParseStatus::Partial;
      } else if (Variant == 5) {
        F.Itanium->ParseStatus = neverd::ExceptionParseStatus::Partial;
        Provenance.Language.ParseStatus = neverd::ExceptionParseStatus::Partial;
      } else if (Variant == 6) {
        Provenance.Structural.ParseStatus =
            neverd::ExceptionParseStatus::Partial;
      } else if (Variant == 7) {
        Provenance.Language.ParseStatus =
            neverd::ExceptionParseStatus::Malformed;
      } else if (Variant == 8) {
        F.Itanium->IsCallSiteAddressForm = false;
      } else if (Variant == 12) {
        F.Personality = neverd::ExceptionPersonality::Unknown;
        F.HandlerDataVA = DataELFData;
      }
      F.rebuildParseSummary();
      State.Img.ExceptionMetadata.Functions.push_back(std::move(F));
      State.Img.ExceptionMetadata.rebuildIndex();
    } else if (Variant == 9 || Variant == 10) {
      auto &Segment = State.Img.Segments.back();
      ASSERT_EQ(Segment.VA, DataELFData);
      llvm::support::endian::write64le(Segment.Data.data(),
                                       DataELFEntry + (Variant == 9 ? 8 : 0));
      State.Img.CodePtrRelocSlots.insert(DataELFData);
    }
    neverd::sdk::SessionTestAccess::resetFunctions(State);
    const auto Text =
        takeString(neverd_code_refs_json(Session, DataELFEntry, 1));
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
    const auto *Rows = Parsed->getAsObject()->getArray("refs");
    ASSERT_TRUE(Rows) << Text;
    unsigned Reads = 0;
    for (const auto &Value : *Rows) {
      const auto &Row = *Value.getAsArray();
      if (Row[2].getAsString() != "read")
        continue;
      ++Reads;
      EXPECT_EQ(std::stoull(Row[0].getAsString()->str(), nullptr, 16),
                DataELFEntry + 8);
      EXPECT_EQ(std::stoull(Row[1].getAsString()->str(), nullptr, 16),
                DataELFData + 0x21);
    }
    const bool Known = Variant <= 2 || Variant == 4 || Variant == 10;
    EXPECT_EQ(Reads, Known ? 1u : 0u) << Text;
    if (Variant == 4)
      EXPECT_EQ(State.Img.ExceptionMetadata.Functions.back().ParseStatus,
                neverd::ExceptionParseStatus::Partial);
    EXPECT_FALSE(State.PipeRan);
  }
}

TEST_F(SessionCAPITest, ReferencePagesReuseImageFactsAndObserveChangedRoots) {
  std::string Code;
  for (uint32_t Word : {0xb0000009u, 0x9100852au, 0xf9400141u, 0xd65f03c0u})
    for (unsigned Byte = 0; Byte < 4; ++Byte)
      Code += static_cast<char>(Word >> (Byte * 8));
  std::string Image = makeDataELF(std::string(64, '\0'), Code);
  llvm::support::endian::write16le(Image.data() + 18, llvm::ELF::EM_AARCH64);
  const auto Input = write("reference-pages.elf", Image);
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, Code.size())};
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  const auto Reads = [&] {
    const auto Text =
        takeString(neverd_code_refs_json(Session, DataELFEntry, 1));
    auto Parsed = llvm::json::parse(Text);
    EXPECT_TRUE(static_cast<bool>(Parsed)) << Text;
    std::vector<uint64_t> Result;
    if (Parsed)
      for (const auto &Value : *Parsed->getAsObject()->getArray("refs")) {
        const auto &Row = *Value.getAsArray();
        if (Row[2].getAsString() == "read")
          Result.push_back(
              std::stoull(Row[1].getAsString()->str(), nullptr, 16));
      }
    return Result;
  };
  const std::vector<uint64_t> Expected{DataELFData + 0x21};
  EXPECT_EQ(Reads(), Expected);
  const auto Original = State.ReferenceImage;
  EXPECT_EQ(Reads(), Expected);
  EXPECT_EQ(State.ReferenceImage, Original);

  // A new independently callable entry cannot inherit the preceding ADRP.
  State.Functions.push_back({DataELFEntry + 4, 12, "independent"});
  State.functionListChanged();
  EXPECT_TRUE(Reads().empty());
  EXPECT_EQ(State.ReferenceImage, Original);
  State.Functions.pop_back();
  State.functionListChanged();
  EXPECT_EQ(Reads(), Expected);

  // A relocated pointer becomes an independent root too. Image mutation
  // retires its index; the same session must not keep the earlier reference.
  auto &Data = State.Img.Segments.back();
  ASSERT_EQ(Data.VA, DataELFData);
  llvm::support::endian::write64le(Data.Data.data(), DataELFEntry + 4);
  State.Img.CodePtrRelocSlots.insert(DataELFData);
  neverd::sdk::SessionTestAccess::clearPipeline(State);
  EXPECT_TRUE(Reads().empty());
  EXPECT_NE(State.ReferenceImage, Original);
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, Code.size())};
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  EXPECT_EQ(Reads(), Expected);
}

TEST(InstructionFlow, UnsizedReferenceTraversalReachesThePhysicalEnd) {
  // More instructions than the former traversal cap, with the only memory
  // reference after the long chain. Its limit is the image and visited PCs.
  constexpr size_t Nops = 65536;
  neverd::BinaryImage Image;
  Image.Arch = neverd::Arch::AArch64;
  Image.Bits = neverd::Bitness::Bits64;
  Image.Format = neverd::BinaryFormat::ELF;
  neverd::Segment Text;
  Text.VA = 0x1000;
  Text.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  const auto Word = [&](uint32_t Value) {
    for (unsigned Byte = 0; Byte < 4; ++Byte)
      Text.Data.push_back(static_cast<uint8_t>(Value >> (8 * Byte)));
  };
  Word(0xd2a0100a); // mov x10, #0x800000
  for (size_t I = 0; I < Nops; ++I)
    Word(0xd503201f);
  const uint64_t ReadAddress = Text.VA + Text.Data.size();
  Word(0xf9400141); // ldr x1, [x10]
  Word(0xd65f03c0);
  Text.Size = Text.FileSz = Text.Data.size();
  Image.Segments.push_back(std::move(Text));
  neverd::Segment Data;
  Data.VA = 0x800000;
  Data.Flags = neverd::SegmentFlags::Readable;
  Data.Data.assign(32, 0);
  Data.Size = Data.FileSz = Data.Data.size();
  Image.Segments.push_back(std::move(Data));
  neverd::sdk::FuncInfo Function{};
  Function.Entry = 0x1000;
  const auto Page = neverd::sdk::SessionTestAccess::functionPage(
      llvm::ArrayRef<neverd::sdk::FuncInfo>(Function), 0, 1);
  size_t Instructions = 0, Reads = 0;
  ASSERT_TRUE(neverd::sdk::SessionTestAccess::decodeFunctionReferences(
      Image, Page,
      [&](size_t, neverd::va_t Address, llvm::StringRef,
          const neverd::sdk::InstructionFlow &Flow, unsigned,
          neverd::InstructionMode) {
        ++Instructions;
        for (const auto &Ref : Flow.Refs)
          if (Ref.Kind == "read") {
            ++Reads;
            EXPECT_EQ(Address, ReadAddress);
            EXPECT_EQ(Ref.To, 0x800000u);
            EXPECT_EQ(Ref.Bytes, 8u);
          }
      }));
  EXPECT_EQ(Instructions, Nops + 3);
  EXPECT_EQ(Reads, 1u);
}

TEST_F(SessionCAPITest, DefinesUTF8TextJoinedToASCIIWords) {
  const std::string Text = "USB接口";
  const auto Input = write("joined-utf8.elf", makeDataELF(Text + '\0'));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  for (const char *Options :
       {static_cast<const char *>(nullptr), R"({"encodings":["utf-8"]})"}) {
    const auto Raw =
        takeString(neverd_string_at(Session, DataELFData, Options));
    auto Parsed = llvm::json::parse(Raw);
    ASSERT_TRUE(static_cast<bool>(Parsed))
        << Raw << takeString(neverd_last_error(Session));
    const auto *Row = Parsed->getAsObject();
    ASSERT_NE(Row, nullptr);
    EXPECT_EQ(Row->getString("value"), Text);
    EXPECT_EQ(Row->getString("encoding"), "utf-8");
    EXPECT_EQ(Row->getInteger("length"), static_cast<int64_t>(Text.size()));
    EXPECT_EQ(Row->getInteger("unit"), 1);
    const auto Definition =
        "{\"kind\":\"string\",\"encoding\":\"utf-8\",\"size\":" +
        std::to_string(Text.size() + 1) + "}";
    EXPECT_EQ(neverd_item_set(Session, DataELFData, Definition.c_str()), 0)
        << takeString(neverd_last_error(Session));
  }
  EXPECT_EQ(
      neverd_string_at(Session, DataELFData, R"({"encodings":["ascii"]})"),
      nullptr);
}

TEST_F(SessionCAPITest, ComputedStringsRetainNativeEntryConditions) {
  // Independent AArch64 bytes initialize GNN\0, then a separate block XORs
  // all four bytes with 0x00212121 and stores foo\0 elsewhere. The image
  // initially contains zeroes, so the output is conditional analysis evidence.
  const uint32_t Words[] = {0xb0000009, // adrp x9, 0x401000
                            0x52800008u | (0x4e47u << 5),
                            0x72a00008u | (0x004eu << 5),
                            0xb9000128, // str w8, [x9]
                            0x14000002, // b decode
                            0xd503201f, // unreachable nop
                            0xb9400128, // decode: ldr w8, [x9]
                            0x5280000au | (0x2121u << 5),
                            0x72a0000au | (0x0021u << 5),
                            0x4a0a0108, // eor w8, w8, w10
                            0xb9002128, // str w8, [x9, #0x20]
                            0xd65f03c0};
  std::string Code;
  for (uint32_t Word : Words)
    for (unsigned Byte = 0; Byte < 4; ++Byte)
      Code += static_cast<char>(Word >> (Byte * 8));
  std::string Image = makeDataELF(std::string(64, '\0'), Code, true);
  llvm::support::endian::write16le(Image.data() + 18, llvm::ELF::EM_AARCH64);
  const auto Input = write("conditional-text.elf", Image);
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, Code.size())};
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  ASSERT_FALSE(State.PipeRan);

  const auto Query =
      takeString(neverd_computed_strings_json(Session, DataELFEntry));
  auto Parsed = llvm::json::parse(Query);
  ASSERT_TRUE(static_cast<bool>(Parsed))
      << Query << takeString(neverd_last_error(Session));
  const auto *Object = Parsed->getAsObject();
  ASSERT_TRUE(Object);
  EXPECT_EQ(Object->getString("function"), "0x4000B0");
  EXPECT_EQ(Object->getBoolean("complete"), true);
  const auto *Rows = Object->getArray("strings");
  ASSERT_TRUE(Rows);
  unsigned Found = 0;
  for (const auto &Item : *Rows) {
    const auto &Row = *Item.getAsObject();
    if (Row.getString("text") != "foo")
      continue;
    ++Found;
    EXPECT_EQ(Row.getString("block"), "0x4000C8");
    // Observations describe the state after the completed original suffix,
    // including RET here, rather than the last STORE's address.
    EXPECT_EQ(Row.getString("instruction"), "0x4000DC");
    EXPECT_EQ(Row.getString("address"), "0x401020");
    EXPECT_EQ(Row.getString("bytes"), "666f6f00");
    EXPECT_EQ(Row.getString("encoding"), "ascii");
    const auto *Inputs = Row.getArray("inputs");
    ASSERT_TRUE(Inputs);
    ASSERT_EQ(Inputs->size(), 4u);
    const unsigned Required[] = {0x47, 0x4e, 0x4e, 0};
    for (unsigned I = 0; I < 4; ++I) {
      const auto &Byte = *(*Inputs)[I].getAsObject();
      EXPECT_EQ(std::stoull(Byte.getString("address")->str(), nullptr, 16),
                DataELFData + I);
      EXPECT_EQ(Byte.getInteger("value"), Required[I]);
      EXPECT_EQ(Byte.getString("initializer"), "0x4000BC");
    }
    const auto *Registers = Row.getArray("entry_registers");
    ASSERT_TRUE(Registers);
    ASSERT_EQ(Registers->size(), 1u);
    const auto &Register = *Registers->front().getAsObject();
    EXPECT_EQ(Register.getString("offset"), "0x48");
    EXPECT_EQ(Register.getInteger("bytes"), 8);
    EXPECT_EQ(Register.getString("value"), "0x401000");
  }
  EXPECT_EQ(Found, 1u) << Query;
  EXPECT_TRUE(State.PipeRan);
  EXPECT_TRUE(State.PipeResult.HighIRDeferred);
  EXPECT_TRUE(State.PipeResult.HighFuncs.empty());
  EXPECT_FALSE(State.PipeResult.LlvmModule);
  EXPECT_TRUE(State.FunctionSources.empty());
  EXPECT_EQ(takeString(neverd_computed_strings_json(Session, DataELFEntry)),
            Query);
  const auto *Bytes = State.Img.readVA(DataELFData, 64);
  ASSERT_TRUE(Bytes);
  EXPECT_TRUE(
      std::all_of(Bytes, Bytes + 64, [](uint8_t Byte) { return Byte == 0; }));
  EXPECT_EQ(neverd_string_at(Session, DataELFData + 0x20, nullptr), nullptr);
}

TEST_F(SessionCAPITest, ComputedStringsReportMissingInput) {
  EXPECT_EQ(neverd_computed_strings_json(nullptr, DataELFEntry), nullptr);
  EXPECT_EQ(neverd_computed_strings_json(Session, DataELFEntry), nullptr);
  EXPECT_EQ(takeString(neverd_last_error(Session)), "no binary loaded");
}

// A 32-bit PE image based at 0x400000 running \p Code at 0x401000, with
// \p Data at 0x402000 and, when \p Relocated lists any, base relocations
// (HIGHLOW) for the code bytes at those offsets.
std::string makePE32(std::string_view Code, std::string_view Data,
                     llvm::ArrayRef<uint16_t> Relocated) {
  constexpr uint32_t ImageBase = 0x400000, Headers = 0x200, Raw = 0x200;
  std::string Reloc;
  const auto put16 = [](std::string &Out, size_t At, uint16_t Value) {
    if (Out.size() < At + 2)
      Out.resize(At + 2);
    Out[At] = static_cast<char>(Value);
    Out[At + 1] = static_cast<char>(Value >> 8);
  };
  const auto put32 = [&](std::string &Out, size_t At, uint32_t Value) {
    put16(Out, At, static_cast<uint16_t>(Value));
    put16(Out, At + 2, static_cast<uint16_t>(Value >> 16));
  };
  if (!Relocated.empty()) {
    // One block for the code page, padded to four bytes with an absolute
    // entry.
    const size_t Entries = (Relocated.size() + 1) / 2 * 2;
    put32(Reloc, 0, 0x1000);
    put32(Reloc, 4, static_cast<uint32_t>(8 + 2 * Entries));
    for (size_t I = 0; I < Entries; ++I)
      put16(Reloc, 8 + 2 * I,
            I < Relocated.size() ? static_cast<uint16_t>(0x3000 | Relocated[I])
                                 : 0);
  }
  struct SectionSpec {
    const char *Name;
    uint32_t Rva;
    std::string_view Bytes;
    uint32_t Flags;
  };
  const SectionSpec Sections[] = {{".text", 0x1000, Code, 0x60000020},
                                  {".rdata", 0x2000, Data, 0x40000040},
                                  {".reloc", 0x3000, Reloc, 0x42000040}};
  const unsigned Count = Relocated.empty() ? 2 : 3;
  std::string Bytes(Headers + Count * Raw, '\0');
  Bytes[0] = 'M';
  Bytes[1] = 'Z';
  put32(Bytes, 0x3c, 0x40);
  Bytes.replace(0x40, 4, std::string("PE\0\0", 4));
  put16(Bytes, 0x44, 0x14c); // Machine: i386
  put16(Bytes, 0x46, static_cast<uint16_t>(Count));
  put16(Bytes, 0x54, 0xe0);   // SizeOfOptionalHeader
  put16(Bytes, 0x56, 0x0102); // Executable, 32-bit
  constexpr size_t Optional = 0x58;
  put16(Bytes, Optional, 0x10b);       // PE32
  put32(Bytes, Optional + 16, 0x1000); // AddressOfEntryPoint
  put32(Bytes, Optional + 28, ImageBase);
  put32(Bytes, Optional + 32, 0x1000);               // SectionAlignment
  put32(Bytes, Optional + 36, 0x200);                // FileAlignment
  put16(Bytes, Optional + 40, 4);                    // OS version
  put16(Bytes, Optional + 48, 4);                    // Subsystem version
  put32(Bytes, Optional + 56, 0x1000 * (Count + 1)); // SizeOfImage
  put32(Bytes, Optional + 60, Headers);
  put16(Bytes, Optional + 68, 3);  // Console
  put32(Bytes, Optional + 92, 16); // NumberOfRvaAndSizes
  if (!Relocated.empty()) {
    put32(Bytes, Optional + 96 + 5 * 8, 0x3000);
    put32(Bytes, Optional + 96 + 5 * 8 + 4,
          static_cast<uint32_t>(Reloc.size()));
  }
  for (unsigned I = 0; I < Count; ++I) {
    const size_t Header = Optional + 0xe0 + 40 * I;
    Bytes.replace(Header, std::strlen(Sections[I].Name), Sections[I].Name);
    put32(Bytes, Header + 8, static_cast<uint32_t>(Sections[I].Bytes.size()));
    put32(Bytes, Header + 12, Sections[I].Rva);
    put32(Bytes, Header + 16, Raw);
    put32(Bytes, Header + 20, Headers + I * Raw);
    put32(Bytes, Header + 36, Sections[I].Flags);
    Bytes.replace(Headers + I * Raw, Sections[I].Bytes.size(),
                  Sections[I].Bytes);
  }
  return Bytes;
}

// A 64-bit PE image based at 0x140000000 running \p Code at 0x140001000.
std::string makePE64(std::string_view Code) {
  constexpr uint64_t ImageBase = 0x140000000;
  constexpr uint32_t Headers = 0x200, Raw = 0x200;
  const auto put16 = [](std::string &Out, size_t At, uint16_t Value) {
    Out[At] = static_cast<char>(Value);
    Out[At + 1] = static_cast<char>(Value >> 8);
  };
  const auto put32 = [&](std::string &Out, size_t At, uint32_t Value) {
    put16(Out, At, static_cast<uint16_t>(Value));
    put16(Out, At + 2, static_cast<uint16_t>(Value >> 16));
  };
  const uint32_t CodeRaw =
      static_cast<uint32_t>((Code.size() + Raw - 1) / Raw * Raw);
  std::string Bytes(Headers + CodeRaw, '\0');
  Bytes[0] = 'M';
  Bytes[1] = 'Z';
  put32(Bytes, 0x3c, 0x40);
  Bytes.replace(0x40, 4, std::string("PE\0\0", 4));
  put16(Bytes, 0x44, 0x8664); // Machine: x86-64
  put16(Bytes, 0x46, 1);
  put16(Bytes, 0x54, 0xf0);   // SizeOfOptionalHeader
  put16(Bytes, 0x56, 0x0022); // Executable, large addresses
  constexpr size_t Optional = 0x58;
  put16(Bytes, Optional, 0x20b);       // PE32+
  put32(Bytes, Optional + 16, 0x1000); // AddressOfEntryPoint
  put32(Bytes, Optional + 24, static_cast<uint32_t>(ImageBase));
  put32(Bytes, Optional + 28, static_cast<uint32_t>(ImageBase >> 32));
  put32(Bytes, Optional + 32, 0x1000); // SectionAlignment
  put32(Bytes, Optional + 36, Raw);    // FileAlignment
  put16(Bytes, Optional + 40, 6);      // OS version
  put16(Bytes, Optional + 48, 6);      // Subsystem version
  put32(Bytes, Optional + 56,
        0x1000 +
            static_cast<uint32_t>((Code.size() + 0xfff) / 0x1000 * 0x1000));
  put32(Bytes, Optional + 60, Headers);
  put16(Bytes, Optional + 68, 3);   // Console
  put32(Bytes, Optional + 108, 16); // NumberOfRvaAndSizes
  const size_t Header = Optional + 0xf0;
  Bytes.replace(Header, 5, ".text");
  put32(Bytes, Header + 8, static_cast<uint32_t>(Code.size()));
  put32(Bytes, Header + 12, 0x1000);
  put32(Bytes, Header + 16, CodeRaw);
  put32(Bytes, Header + 20, Headers);
  put32(Bytes, Header + 36, 0x60000020);
  Bytes.replace(Headers, Code.size(), Code);
  return Bytes;
}

TEST_F(SessionCAPITest, PEHeadersDistinguishMissingAndPartialCallbackTables) {
  for (const auto State : {"absent", "complete", "partial"}) {
    SCOPED_TRACE(State);
    const std::string_view Kind(State);
    auto Image = makePE32(std::string("\xc3", 1), std::string(48, '\0'), {});
    if (Kind != "absent") {
      // The fixture's read-only section holds the TLS directory and table.
      constexpr size_t TLSDirectory = 0x58 + 96 + 9 * 8;
      constexpr size_t Data = 0x400;
      llvm::support::endian::write32le(Image.data() + TLSDirectory, 0x2000);
      llvm::support::endian::write32le(Image.data() + TLSDirectory + 4, 24);
      llvm::support::endian::write32le(Image.data() + Data + 12, 0x402020);
      llvm::support::endian::write32le(Image.data() + Data + 32, 0x401000);
      if (Kind == "partial")
        llvm::support::endian::write32le(Image.data() + Data + 36, 0x402000);
    }
    const auto File = write(std::string(State) + ".exe", Image);
    ASSERT_EQ(neverd_session_load(Session, File.c_str()), 1)
        << takeString(neverd_last_error(Session));
    auto Headers = llvm::json::parse(takeString(neverd_headers_json(Session)));
    ASSERT_TRUE(static_cast<bool>(Headers))
        << llvm::toString(Headers.takeError());
    ASSERT_NE(Headers->getAsObject(), nullptr);
    const auto *PE = Headers->getAsObject()->getObject("pe");
    ASSERT_NE(PE, nullptr);
    EXPECT_EQ(PE->getInteger("subsystem"), 3);
    EXPECT_EQ(PE->getString("subsystem_source"), "pe_optional_header");
    EXPECT_EQ(PE->getString("subsystem_name"), "windows_console");
    if (Kind == "absent") {
      EXPECT_EQ(PE->get("tls_callback_table"), nullptr);
      continue;
    }
    const auto *Table = PE->getObject("tls_callback_table");
    ASSERT_NE(Table, nullptr);
    EXPECT_EQ(Table->getString("address"), "0x402020");
    EXPECT_EQ(Table->getBoolean("complete"), Kind == "complete");
    const auto *Callbacks = Table->getArray("callbacks");
    ASSERT_NE(Callbacks, nullptr);
    ASSERT_EQ(Callbacks->size(), 1u);
    const auto *Callback = Callbacks->front().getAsObject();
    ASSERT_NE(Callback, nullptr);
    EXPECT_EQ(Callback->getString("slot"), "0x402020");
    EXPECT_EQ(Callback->getString("entry"), "0x401000");
  }
}

// The loader reads a section whose VirtualSize is zero as its raw size, and
// the headers query reads that image's callback table the same way.
TEST_F(SessionCAPITest, PEHeadersReadCallbackTablesInUnsizedSections) {
  auto Image = makePE32(std::string("\xc3", 1), std::string(48, '\0'), {});
  constexpr size_t Optional = 0x58;
  constexpr size_t TLSDirectory = Optional + 96 + 9 * 8;
  constexpr size_t DataVirtualSize = Optional + 0xe0 + 40 + 8;
  constexpr size_t Data = 0x400;
  llvm::support::endian::write32le(Image.data() + TLSDirectory, 0x2000);
  llvm::support::endian::write32le(Image.data() + TLSDirectory + 4, 24);
  llvm::support::endian::write32le(Image.data() + DataVirtualSize, 0);
  llvm::support::endian::write32le(Image.data() + Data + 12, 0x402020);
  llvm::support::endian::write32le(Image.data() + Data + 32, 0x401000);
  const auto File = write("unsized.exe", Image);
  ASSERT_EQ(neverd_session_load(Session, File.c_str()), 1)
      << takeString(neverd_last_error(Session));
  auto Headers = llvm::json::parse(takeString(neverd_headers_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Headers))
      << llvm::toString(Headers.takeError());
  ASSERT_NE(Headers->getAsObject(), nullptr);
  const auto *PE = Headers->getAsObject()->getObject("pe");
  ASSERT_NE(PE, nullptr);
  const auto *Table = PE->getObject("tls_callback_table");
  ASSERT_NE(Table, nullptr);
  EXPECT_EQ(Table->getString("address"), "0x402020");
  EXPECT_EQ(Table->getBoolean("complete"), true);
  const auto *Callbacks = Table->getArray("callbacks");
  ASSERT_NE(Callbacks, nullptr);
  ASSERT_EQ(Callbacks->size(), 1u);
  const auto *Callback = Callbacks->front().getAsObject();
  ASSERT_NE(Callback, nullptr);
  EXPECT_EQ(Callback->getString("slot"), "0x402020");
  EXPECT_EQ(Callback->getString("entry"), "0x401000");
}

TEST_F(SessionCAPITest, RelocatedImmediatesAreOffsetsAndNumbersAreNot) {
  // push 0x402000; mov dword ptr [esp], 0x402000; mov eax, 0x402006; ret
  using namespace std::string_view_literals;
  constexpr auto Code = "\x68\x00\x20\x40\x00"
                        "\xc7\x04\x24\x00\x20\x40\x00"
                        "\xb8\x06\x20\x40\x00"
                        "\xc3"sv;
  constexpr auto Data = "hello\0world\0"sv;
  const auto offsets = [&](bool Relocated) {
    const uint16_t Fields[] = {0x001, 0x008, 0x00d};
    const auto Input =
        write(Relocated ? "relocated.exe" : "fixed.exe",
              makePE32(Code, Data,
                       Relocated ? llvm::ArrayRef<uint16_t>(Fields)
                                 : llvm::ArrayRef<uint16_t>()));
    EXPECT_EQ(neverd_session_load(Session, Input.c_str()), 1)
        << takeString(neverd_last_error(Session));
    std::vector<uint64_t> Targets;
    const auto Text = takeString(
        neverd_disasm_json_ex(Session, 0x401000, 4, NEVERD_DISASM_FLOW));
    auto Parsed = llvm::json::parse(Text);
    EXPECT_TRUE(static_cast<bool>(Parsed)) << Text;
    if (!Parsed)
      return Targets;
    for (const auto &Row : *Parsed->getAsArray())
      if (const auto *Refs = Row.getAsObject()->getArray("refs"))
        for (const auto &Ref : *Refs)
          if (Ref.getAsObject()->getString("kind") == "offset")
            Targets.push_back(std::stoull(
                Ref.getAsObject()->getString("to")->str(), nullptr, 16));
    return Targets;
  };
  // The loader relocates each immediate, so each is an address.
  EXPECT_EQ(offsets(true),
            (std::vector<uint64_t>{0x402000, 0x402000, 0x402006}));
  ASSERT_GE(neverd_session_discover_functions(Session), 1);
  const auto Refs =
      takeString(neverd_string_refs_json(Session, nullptr, 0, 16));
  EXPECT_NE(
      Refs.find(
          R"(["0x401000","0x402000","0x402000",0,"offset",null,"push 0x402000"])"),
      std::string::npos)
      << Refs;
  EXPECT_NE(
      Refs.find(
          R"(["0x40100C","0x402006","0x402006",0,"offset",null,"mov eax, 0x402006"])"),
      std::string::npos)
      << Refs;
  // Without relocations the same immediates are numbers.
  EXPECT_TRUE(offsets(false).empty());
}

TEST_F(SessionCAPITest, HexDumpsCrossGapsAndReadTextInAnyEncoding) {
  // GBK "\u4e2d\u6587" then "ab", in the data segment after a gap.
  constexpr char Data[] = "\xd6\xd0\xce\xc4"
                          "ab";
  const auto Input =
      write("hex-dump.elf", makeDataELF(std::string_view(Data, 6)));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  // The bytes before the data segment are unmapped; the dump goes on past
  // them and leaves out the unmapped lines after the last mapped byte.
  const auto Dump =
      takeString(neverd_hex_dump_ex(Session, DataELFData - 16, 48, "gbk"));
  const auto Lines = llvm::StringRef(Dump).split('\n');
  EXPECT_TRUE(Lines.first.contains("?? ?? ?? ?? ?? ?? ?? ??")) << Dump;
  EXPECT_TRUE(
      Lines.second.contains("d6 d0 ce c4 61 62 ?? ??  ?? ?? ?? ?? ?? ?? ?? ??"))
      << Dump;
  // Each wide character draws two columns over its two bytes; the segment
  // ends after "ab".
  EXPECT_TRUE(Lines.second.contains("|\xe4\xb8\xad\xe6\x96\x87"
                                    "ab          |"))
      << Dump;
  EXPECT_EQ(llvm::StringRef(Dump).count('\n'), 2u) << Dump;
  // ASCII by default, and an unknown encoding fails.
  EXPECT_TRUE(
      llvm::StringRef(takeString(neverd_hex_dump(Session, DataELFData, 6)))
          .contains("|....ab|"));
  EXPECT_EQ(neverd_hex_dump_ex(Session, DataELFData, 6, "klingon"), nullptr);
  EXPECT_EQ(neverd_hex_dump(Session, DataELFData + 0x100000, 16), nullptr);
}

TEST_F(SessionCAPITest, StringScanFindsUTF8AndWideStringsByOption) {
  // "hello", UTF-8 "中文字符" and UTF-16LE "Wide text", each terminated.
  constexpr char Data[] = "hello\0"
                          "\xe4\xb8\xad\xe6\x96\x87\xe5\xad\x97\xe7\xac\xa6\0"
                          "\0"
                          "W\0i\0d\0e\0 \0t\0e\0x\0t\0\0\0";
  const auto Input = write(
      "strings.elf", makeDataELF(std::string_view(Data, sizeof(Data) - 1)));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Scan = [&](const char *Options) {
    const char *Raw = neverd_strings_ex_json(Session, Options);
    if (!Raw)
      return std::string("error: ") + takeString(neverd_last_error(Session));
    return takeString(Raw);
  };
  const auto Defaults = Scan(nullptr);
  auto Parsed = llvm::json::parse(Defaults);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Defaults;
  const auto *Rows = Parsed->getAsArray();
  ASSERT_TRUE(Rows && Rows->size() == 3) << Defaults;
  const auto Field = [&](size_t Row, llvm::StringRef Key) {
    return (*Rows)[Row].getAsObject()->getString(Key).value_or("").str();
  };
  EXPECT_EQ(Field(0, "encoding"), "ascii");
  EXPECT_EQ(Field(0, "addr"), "0x401000");
  EXPECT_EQ(Field(1, "encoding"), "utf-8");
  EXPECT_EQ(Field(1, "value"),
            "\xe4\xb8\xad\xe6\x96\x87\xe5\xad\x97\xe7\xac\xa6");
  EXPECT_EQ((*Rows)[1].getAsObject()->getInteger("chars"), 4);
  EXPECT_EQ(Field(2, "encoding"), "utf-16le");
  EXPECT_EQ(Field(2, "value"), "Wide text");
  EXPECT_EQ((*Rows)[2].getAsObject()->getInteger("length"), 18);

  // Options select encodings and the minimum length.
  EXPECT_EQ(Scan(R"({"encodings":["utf-16le"]})").find("hello"),
            std::string::npos);
  EXPECT_EQ(Scan(R"({"min_length":6})").find("hello"), std::string::npos);
  // Malformed options fail clearly.
  EXPECT_EQ(Scan(R"({"encodings":["ebcdic"]})"),
            "error: unknown string encoding: ebcdic");
  EXPECT_EQ(Scan(R"({"min_length":0})"),
            "error: min_length must be an integer from 1 to 1024");
  EXPECT_EQ(Scan(R"({"limit":3})"), "error: unknown string option: limit");
  EXPECT_EQ(Scan(R"({"preferred":"utf-8"})"),
            "error: preferred must name a legacy code page");
  EXPECT_EQ(Scan("[]"), "error: string options must be a JSON object");

  // Pages of one string read the same rows from a cursor, ending with none.
  std::string Paged = "[";
  for (std::optional<uint64_t> Cursor = 0; Cursor;) {
    const auto Page =
        takeString(neverd_strings_page_json(Session, nullptr, *Cursor, 1));
    auto PageJson = llvm::json::parse(Page);
    ASSERT_TRUE(static_cast<bool>(PageJson)) << Page;
    const auto *Object = PageJson->getAsObject();
    const auto *Strings = Object->getArray("strings");
    ASSERT_TRUE(Strings && Strings->size() == 1) << Page;
    if (Paged.size() > 1)
      Paged += ",";
    Paged += llvm::formatv("{0}", (*Strings)[0]).str();
    Cursor.reset();
    if (const auto Next = Object->getString("next_addr")) {
      uint64_t Value = 0;
      ASSERT_FALSE(Next->getAsInteger(0, Value)) << Page;
      Cursor = Value;
    }
  }
  EXPECT_EQ(Paged + "]", Defaults);
  EXPECT_EQ(takeString(neverd_strings_page_json(Session, nullptr,
                                                0x401000 + 0x1000, 8)),
            "{\"next_addr\":null,\"strings\":[]}");
  EXPECT_EQ(neverd_strings_page_json(Session, R"({"min_length":0})", 0, 8),
            nullptr);

  const auto Encodings = takeString(neverd_string_encodings_json());
  EXPECT_NE(Encodings.find(R"("name":"utf-16le","spelling":"UTF-16LE")"),
            std::string::npos)
      << Encodings;
}

TEST_F(SessionCAPITest, StringScanReadsTheCodePagesSearched) {
  // "中文字符串" in GBK after a NUL.
  constexpr char Data[] = "\0\xd6\xd0\xce\xc4\xd7\xd6\xb7\xfb\xb4\xae\0";
  const auto Input =
      write("gbk.elf", makeDataELF(std::string_view(Data, sizeof(Data) - 1)));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  constexpr char Found[] =
      "[{\"addr\":\"0x401001\",\"chars\":5,\"encoding\":\"gbk\","
      "\"length\":10,\"value\":\"\xe4\xb8\xad\xe6\x96\x87\xe5\xad"
      "\x97\xe7\xac\xa6\xe4\xb8\xb2\"}]";
  // The common code pages are searched by default, and an alias names one.
  EXPECT_EQ(takeString(neverd_strings_ex_json(Session, nullptr)), Found);
  EXPECT_EQ(takeString(neverd_strings_ex_json(
                Session, R"({"encodings":["ascii","cp936"]})")),
            Found);
  EXPECT_EQ(
      takeString(neverd_strings_ex_json(Session, R"({"encodings":["ascii"]})")),
      "[]");
}

// The sectionless code of makeNativeELF under one .text section, with a
// function symbol at its entry and data symbols of \p Data, each at an
// offset into \p Body.
std::string
makeSymbolsELF(std::string_view Body,
               const std::vector<std::pair<std::string, uint64_t>> &Data) {
  using ELF = llvm::object::ELF64LE;
  using namespace llvm::ELF;
  std::string Bytes = makeNativeELF(false, 0x400000, {}, Body);
  ELF::Ehdr Header{};
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  std::array<ELF::Shdr, 5> Sections{};
  Sections[1].sh_name = 1;
  Sections[1].sh_type = SHT_PROGBITS;
  Sections[1].sh_flags = SHF_ALLOC | SHF_EXECINSTR;
  Sections[1].sh_addr = Header.e_entry;
  Sections[1].sh_offset = sizeof(ELF::Ehdr) + sizeof(ELF::Phdr);
  Sections[1].sh_size = Body.size();
  Sections[1].sh_addralign = 1;

  std::string Names(1, '\0');
  std::vector<ELF::Sym> Symbols(2 + Data.size());
  const auto Name = [&](const std::string &Text) {
    const auto Offset = static_cast<uint32_t>(Names.size());
    Names += Text + '\0';
    return Offset;
  };
  Symbols[1].st_name = Name("entry");
  Symbols[1].setBindingAndType(STB_GLOBAL, STT_FUNC);
  Symbols[1].st_shndx = 1;
  Symbols[1].st_value = Header.e_entry;
  Symbols[1].st_size = 1;
  for (size_t I = 0; I < Data.size(); ++I) {
    ELF::Sym &Symbol = Symbols[2 + I];
    Symbol.st_name = Name(Data[I].first);
    Symbol.setBindingAndType(STB_GLOBAL, STT_OBJECT);
    Symbol.st_shndx = 1;
    Symbol.st_value = Header.e_entry + Data[I].second;
  }
  Bytes.resize((Bytes.size() + 7) & ~size_t(7), '\0');
  Sections[2].sh_name = 7;
  Sections[2].sh_type = SHT_SYMTAB;
  Sections[2].sh_offset = Bytes.size();
  Sections[2].sh_size = Symbols.size() * sizeof(ELF::Sym);
  Sections[2].sh_link = 3;
  Sections[2].sh_info = 1;
  Sections[2].sh_addralign = 8;
  Sections[2].sh_entsize = sizeof(ELF::Sym);
  Bytes.append(reinterpret_cast<const char *>(Symbols.data()),
               Symbols.size() * sizeof(ELF::Sym));
  Sections[3].sh_name = 15;
  Sections[3].sh_type = SHT_STRTAB;
  Sections[3].sh_offset = Bytes.size();
  Sections[3].sh_size = Names.size();
  Sections[3].sh_addralign = 1;
  Bytes += Names;
  constexpr char SectionNames[] = "\0.text\0.symtab\0.strtab\0.shstrtab";
  Sections[4].sh_name = 23;
  Sections[4].sh_type = SHT_STRTAB;
  Sections[4].sh_offset = Bytes.size();
  Sections[4].sh_size = sizeof(SectionNames);
  Sections[4].sh_addralign = 1;
  Bytes.append(SectionNames, sizeof(SectionNames));
  Bytes.resize((Bytes.size() + 7) & ~size_t(7), '\0');
  Header.e_shoff = Bytes.size();
  Header.e_shnum = Sections.size();
  Header.e_shstrndx = 4;
  Bytes.append(reinterpret_cast<const char *>(Sections.data()),
               sizeof(Sections));
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  return Bytes;
}

TEST_F(SessionCAPITest, UnmappedSectionsCannotRescanAZeroBasedCodeSegment) {
  using ELF = llvm::object::ELF64LE;
  using namespace llvm::ELF;
  std::string Code(64, '\0');
  Code[0] = '\xc3';
  Code.replace(1, 13, "NOT_A_LITERAL");
  Code.replace(32, 11, "MAPPED_TEXT");
  std::string Bytes = makeNativeELF(false, 0, {}, Code);
  ELF::Ehdr Header;
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  std::array<ELF::Shdr, 5> Sections{};
  Sections[1].sh_name = 1;
  Sections[1].sh_type = SHT_PROGBITS;
  Sections[1].sh_flags = SHF_ALLOC | SHF_EXECINSTR;
  Sections[1].sh_addr = Header.e_entry;
  Sections[1].sh_offset = Header.e_entry;
  Sections[1].sh_size = Code.size();
  Sections[1].sh_addralign = 1;
  Sections[2].sh_name = 7;
  Sections[2].sh_type = SHT_PROGBITS;
  Sections[2].sh_flags = SHF_ALLOC;
  Sections[2].sh_addr = Header.e_entry + 32;
  Sections[2].sh_offset = Header.e_entry + 32;
  Sections[2].sh_size = 12;
  Sections[2].sh_addralign = 1;
  Sections[3].sh_name = 15;
  Sections[3].sh_type = SHT_PROGBITS;
  Sections[3].sh_offset = Bytes.size();
  Sections[3].sh_size = 2048;
  Sections[3].sh_addralign = 1;
  Bytes.append(2048, '\0');
  constexpr char Names[] = "\0.text\0.rodata\0.debug_str\0.shstrtab";
  Sections[4].sh_name = 26;
  Sections[4].sh_type = SHT_STRTAB;
  Sections[4].sh_offset = Bytes.size();
  Sections[4].sh_size = sizeof(Names);
  Sections[4].sh_addralign = 1;
  Bytes.append(Names, sizeof(Names));
  Bytes.resize((Bytes.size() + 7) & ~size_t(7), '\0');
  Header.e_shoff = Bytes.size();
  Header.e_shnum = Sections.size();
  Header.e_shstrndx = 4;
  Bytes.append(reinterpret_cast<const char *>(Sections.data()),
               sizeof(Sections));
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  const auto Input = write("nonallocated-sections.elf", Bytes);
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Text =
      takeString(neverd_strings_ex_json(Session, R"({"encodings":["ascii"]})"));
  auto Parsed = llvm::json::parse(Text);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
  const auto *Rows = Parsed->getAsArray();
  ASSERT_TRUE(Rows);
  ASSERT_EQ(Rows->size(), 1u) << Text;
  EXPECT_EQ(Rows->front().getAsObject()->getString("value"), "MAPPED_TEXT");
}

TEST_F(SessionCAPITest, FastViewPagesTheFastRouteWithoutAnalysis) {
  // The fast decompile route's text of a function, paged as the other views
  // are: the line of each statement anchored to its instruction, and no
  // analysis of the function asked for.
  const auto Input = write("fast.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const uint64_t Entry = 0x400000 + sizeof(llvm::object::ELF64LE::Ehdr) +
                         sizeof(llvm::object::ELF64LE::Phdr);
  ASSERT_EQ(neverd_prepare_function_view(Session, Entry, "fast"), 1);
  auto Page = llvm::json::parse(
      takeString(neverd_ir_view_json(Session, Entry, "fast", 0, 2048)));
  ASSERT_TRUE(static_cast<bool>(Page));
  const llvm::json::Object &Object = *Page->getAsObject();
  EXPECT_EQ(Object.getString("representation"), "fast");
  EXPECT_EQ(Object.getString("mapping_status"), "instruction_anchors");
  EXPECT_EQ(Object.getBoolean("complete"), true);
  EXPECT_FALSE(Object.get("left_out"));
  const std::string Text = Object.getString("text").value_or("").str();
  llvm::SmallVector<llvm::StringRef, 8> Lines;
  llvm::StringRef(Text).split(Lines, '\n');
  // mov $7, %eax; ret: the return, at the ret five bytes in, which the mov
  // goes into.
  bool Returned = false;
  for (const llvm::json::Value &Row : *Object.getArray("rows")) {
    const llvm::json::Object &Line = *Row.getAsObject();
    const auto Number = static_cast<size_t>(*Line.getInteger("line"));
    ASSERT_LT(Number, Lines.size());
    const llvm::json::Array &Addresses = *Line.getArray("addresses");
    if (Lines[Number].trim() == "return 7;") {
      Returned = true;
      ASSERT_EQ(Addresses.size(), 2u);
      EXPECT_EQ(Addresses[0].getAsString(), "0x" + llvm::utohexstr(Entry + 5));
      EXPECT_EQ(Addresses[1].getAsString(), "0x" + llvm::utohexstr(Entry));
      EXPECT_EQ(Line.getString("kind"), "statement");
    } else {
      EXPECT_TRUE(Addresses.empty()) << Lines[Number].str();
    }
  }
  EXPECT_TRUE(Returned) << Text;

  // A function the route leaves out pages as its note, and says why.
  neverd_session_t Other = neverd_session_create();
  const auto X87 = write("x87.elf", makeNativeELF(false, 0x400000, {},
                                                  std::string("\xd9\xe8\xc3")));
  ASSERT_EQ(neverd_session_load(Other, X87.c_str()), 1);
  auto Left = llvm::json::parse(
      takeString(neverd_ir_view_json(Other, Entry, "fast", 0, 2048)));
  neverd_session_destroy(Other);
  ASSERT_TRUE(static_cast<bool>(Left));
  EXPECT_EQ(Left->getAsObject()->getString("left_out"),
            "it returns a value on the x87 register stack, which the text "
            "does not write");
}

TEST_F(SessionCAPITest, FastPageRowsKeepTheStatementAddressFirst) {
  const auto Input = write("row-order.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Page = [&](size_t Offset) {
    return takeString(
        neverd_ir_view_json(Session, Entry, "fast-local", Offset, 2));
  };
  ASSERT_FALSE(Page(0).empty());
  auto &View = *neverd::sdk::toSession(Session)->FastView;
  ASSERT_EQ(View.Local.Output.Functions.size(), 1u);
  auto &Function = View.Local.Output.Functions.front();
  // Statement order can differ from address order. A line with no statement
  // has no anchor, even if an instruction was placed there for navigation.
  constexpr uint64_t High = 0xfedcba9876543210ULL;
  Function.Text = "start\n\"quoted\"\\end\nlast\n\n";
  Function.Lines = {{0, High}, {2, 0xab}};
  Function.Instructions = {{0, 0}, {0xa, 2}, {0xab, 2}, {0xcc, 1}, {High, 0}};
  View.LocalLineStarts.clear();

  auto First = llvm::json::parse(Page(0));
  ASSERT_TRUE(bool(First));
  const auto *Head = First->getAsObject();
  ASSERT_TRUE(Head);
  EXPECT_EQ(Head->getString("text"), "start\n\"quoted\"\\end\n");
  const auto *Rows = Head->getArray("rows");
  ASSERT_TRUE(Rows);
  ASSERT_EQ(Rows->size(), 2u);
  const auto &Start = *Rows->front().getAsObject();
  const auto &Text = *Rows->back().getAsObject();
  EXPECT_EQ(Start.getString("kind"), "statement");
  EXPECT_EQ(Start.getString("mapping_status"), "instruction_anchor");
  const auto &A = *Start.getArray("addresses");
  ASSERT_EQ(A.size(), 2u);
  EXPECT_EQ(A[0].getAsString(), "0xFEDCBA9876543210");
  EXPECT_EQ(A[1].getAsString(), "0x0");
  EXPECT_EQ(Text.getString("kind"), "text");
  EXPECT_EQ(Text.getString("mapping_status"), "unmapped");
  EXPECT_TRUE(Text.getArray("addresses")->empty());

  auto Last = llvm::json::parse(Page(2));
  ASSERT_TRUE(bool(Last));
  const auto &Tail = *Last->getAsObject()->getArray("rows");
  ASSERT_EQ(Tail.size(), 1u);
  const auto &End = *Tail.front().getAsObject();
  EXPECT_EQ(End.getInteger("line"), 2);
  EXPECT_EQ(End.getInteger("object_id"), 2);
  const auto &B = *End.getArray("addresses");
  ASSERT_EQ(B.size(), 2u);
  EXPECT_EQ(B[0].getAsString(), "0xAB");
  EXPECT_EQ(B[1].getAsString(), "0xA");
}

TEST_F(SessionCAPITest, FastPageWindowsKeepDiscontiguousInstructions) {
  const auto Input = write("windows.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Page = [&](size_t Offset, size_t Count = 1) {
    return takeString(
        neverd_ir_view_json(Session, Entry, "fast-local", Offset, Count));
  };
  const std::string Original = Page(0);
  ASSERT_FALSE(Original.empty());
  auto &View = *neverd::sdk::toSession(Session)->FastView;
  ASSERT_EQ(View.Local.Output.Functions.size(), 1u);
  auto &Function = View.Local.Output.Functions.front();
  constexpr uint16_t W = neverd::sdk::kFastViewLinesPerGroup;
  constexpr uint16_t Last = neverd::sdk::kMinFastViewIndexedLines;
  Function.Text.clear();
  for (size_t I = 0; I <= Last; ++I)
    Function.Text += "x\n";
  Function.Lines = {{W - 1, 0x15}, {W, 0x12}, {Last, 0x13}};
  Function.Instructions = {{0x11, W - 1}, {0x12, W},    {0x13, Last}, {0x14, W},
                           {0x15, W - 1}, {0x16, Last}, {0x17, W - 1}};
  View.LocalLineStarts.clear();
  const std::string Across = Page(W - 1, 2);
  EXPECT_TRUE(View.Windows.Groups.empty());
  EXPECT_NE(Across.find(R"(["0x15","0x11","0x17"])"), std::string::npos);
  EXPECT_NE(Across.find(R"(["0x12","0x14"])"), std::string::npos);
  const std::string Tail = Page(Last);
  ASSERT_FALSE(View.Windows.Groups.empty());
  EXPECT_NE(Tail.find(R"(["0x13","0x16"])"), std::string::npos);
  EXPECT_EQ(Page(W - 1, 2), Across);
  EXPECT_EQ(Page(Last), Tail);
  EXPECT_NE(Page(2 * W).find(R"("addresses":[])"), std::string::npos);
  EXPECT_NE(Page(Last + 1).find(R"("rows":[])"), std::string::npos);

  // Replace the same slot with a short map. Its anchor prefix and an
  // extra, earlier instruction must not shift the interval being visited.
  Function.Lines.clear();
  Function.Instructions.clear();
  View.Local.Maps = {{0x10,
                      3,
                      {{5, W - 1},
                       {2, W},
                       {3, Last},
                       {0, 2 * W},
                       {1, W - 1},
                       {2, W},
                       {3, Last},
                       {4, W},
                       {5, W - 1},
                       {6, Last},
                       {7, W - 1}}}};
  View.LocalLineStarts.clear();
  EXPECT_EQ(Page(W - 1, 2), Across);
  EXPECT_TRUE(View.Windows.Groups.empty());
  EXPECT_EQ(Page(Last), Tail);
  EXPECT_EQ(Page(W - 1, 2), Across);
  EXPECT_EQ(Page(Last), Tail);
  View.Local.Maps.clear();
  View.LocalIsPreview = true;
  EXPECT_EQ(Page(0), Original);
  EXPECT_TRUE(View.Windows.Groups.empty());
}

TEST_F(SessionCAPITest, FastPageAdvancesOrRejectsAnOversizedLine) {
  const auto Input = write("page-limit.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Page = [&](size_t Offset) {
    return takeString(
        neverd_ir_view_json(Session, Entry, "fast-local", Offset, 4));
  };
  ASSERT_FALSE(Page(0).empty());
  auto &View = *neverd::sdk::toSession(Session)->FastView;
  // Supply the text at the paging boundary, independently of the printer's
  // expression limits. The newline belongs to the line before it.
  constexpr size_t Budget = neverd::limits::kMaxViewPageBytes;
  ASSERT_EQ(View.Local.Output.Functions.size(), 1u);
  auto &Function = View.Local.Output.Functions.front();
  Function.Text.assign(Budget - 1, 'a');
  Function.Text.push_back('\n');
  Function.Text.append(Budget, 'b');
  Function.Text += "\n\"tail\"\n\n";
  Function.Lines = {{2, Entry}};
  Function.Instructions = {{Entry, 2}};
  View.LocalLineStarts.clear();

  auto First = llvm::json::parse(Page(0));
  ASSERT_TRUE(static_cast<bool>(First));
  const auto &Head = *First->getAsObject();
  EXPECT_EQ(Head.getString("text").value_or("").size(), Budget);
  EXPECT_EQ(Head.getInteger("next_offset"), 1);
  EXPECT_EQ(Head.getBoolean("complete"), false);
  EXPECT_EQ(Head.getArray("rows")->size(), 1u);

  // An empty page with next_offset == 1 would ask the client to retry
  // the same line forever.
  EXPECT_TRUE(Page(1).empty());
  EXPECT_NE(takeString(neverd_last_error(Session)).find("line"),
            std::string::npos);

  auto Last = llvm::json::parse(Page(2));
  ASSERT_TRUE(static_cast<bool>(Last));
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
  const auto &Tail = *Last->getAsObject();
  EXPECT_EQ(Tail.getString("text"), "\"tail\"\n");
  EXPECT_EQ(Tail.getInteger("total_lines"), 3);
  EXPECT_EQ(Tail.getBoolean("complete"), true);
  EXPECT_TRUE(Tail.get("next_offset")->getAsNull());
  ASSERT_EQ(Tail.getArray("rows")->size(), 1u);
  const auto &Row = *Tail.getArray("rows")->front().getAsObject();
  EXPECT_EQ(Row.getInteger("line"), 2);
  EXPECT_EQ(Row.getString("mapping_status"), "instruction_anchor");
}

TEST_F(SessionCAPITest, FastReadsRestrictTheLoadOfARM64PEImagesOnly) {
  // A restricted load leaves an x86 PE image's import thunks unregistered,
  // and calls through them lose the arguments the full load gives them.
  std::string PE64 = makePE64(std::string("\xc3", 1));
  const auto X64 = write("restrict-x64.exe", PE64);
  EXPECT_FALSE(neverd::sdk::fastReadMayRestrictLoad(X64.c_str()));
  const auto X86 =
      write("restrict-x86.exe", makePE32(std::string("\xc3", 1), {}, {}));
  EXPECT_FALSE(neverd::sdk::fastReadMayRestrictLoad(X86.c_str()));
  // The same image as an ARM64 one: the file header's machine decides.
  const size_t Machine =
      llvm::support::endian::read32le(PE64.data() + 0x3c) + 4;
  // IMAGE_FILE_MACHINE_ARM64, which <windows.h> defines as a macro.
  constexpr uint16_t MachineARM64 = 0xAA64;
  PE64[Machine] = static_cast<char>(MachineARM64);
  PE64[Machine + 1] = static_cast<char>(MachineARM64 >> 8);
  const auto ARM64 = write("restrict-arm64.exe", PE64);
  EXPECT_TRUE(neverd::sdk::fastReadMayRestrictLoad(ARM64.c_str()));
  // Another file keeps what its loader does with a restriction.
  const auto ELF = write("restrict.elf", makeNativeELF(false));
  EXPECT_TRUE(neverd::sdk::fastReadMayRestrictLoad(ELF.c_str()));
  EXPECT_TRUE(neverd::sdk::fastReadMayRestrictLoad(
      (Directory / "missing.exe").string().c_str()));
}

TEST_F(SessionCAPITest, FastTextWriterGivesTheWholeTextInPieces) {
  struct Received {
    std::string Text;
    size_t Pieces = 0;
  };
  const auto Collect = [](void *Context, const char *Bytes, size_t Size) {
    auto &Into = *static_cast<Received *>(Context);
    Into.Text.append(Bytes, Size);
    ++Into.Pieces;
  };

  // Without an image the route reads nothing and writes nothing.
  Received None;
  EXPECT_EQ(neverd::sdk::writeFastDecompile(Session, Collect, &None), -1);
  EXPECT_EQ(takeString(neverd_last_error(Session)), "no binary loaded");
  EXPECT_EQ(None.Pieces, 0u);

  // The pieces make the text neverd_fast_decompile() gives in one string.
  const auto Input = write("fast-written.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  Received Whole;
  ASSERT_EQ(neverd::sdk::writeFastDecompile(Session, Collect, &Whole), 0)
      << takeString(neverd_last_error(Session));
  const std::string Expected = takeString(neverd_fast_decompile(Session));
  ASSERT_FALSE(Expected.empty());
  EXPECT_NE(Expected.find("return 7;"), std::string::npos) << Expected;
  EXPECT_EQ(Whole.Text, Expected);
  EXPECT_GE(Whole.Pieces, 1u);
}

TEST_F(SessionCAPITest, BoundedFastMissLeavesTheWholeImageReadAvailable) {
  const auto Input = write("fast-page.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const uint64_t Entry = 0x400000 + sizeof(llvm::object::ELF64LE::Ehdr) +
                         sizeof(llvm::object::ELF64LE::Phdr);
  ASSERT_EQ(neverd_prepare_function_view(Session, Entry, "fast-bounded"), 1);
  auto Miss = llvm::json::parse(
      takeString(neverd_ir_view_json(Session, Entry, "fast-bounded", 0, 8)));
  ASSERT_TRUE(bool(Miss));
  EXPECT_EQ(Miss->getAsObject()->getString("mapping_status"),
            "needs_full_fast_analysis");
  ASSERT_TRUE(neverd::sdk::toSession(Session)->FastView);
  EXPECT_FALSE(neverd::sdk::toSession(Session)->FastView->Complete);
  const auto Whole =
      takeString(neverd_ir_view_json(Session, Entry, "fast", 0, 8));
  EXPECT_EQ(
      takeString(neverd_ir_view_json(Session, Entry, "fast-bounded", 0, 8)),
      Whole);
}

TEST_F(SessionCAPITest, FastPagesDistinguishPartialRecoveryFromPagination) {
  // A complete move followed by the first byte of a two-byte opcode.
  constexpr std::string_view Code("\xb8\x07\0\0\0\x0f", 6);
  const auto Input =
      write("short-tail.elf", makeNativeELF(false, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Check = [&](const char *Stage) {
    SCOPED_TRACE(Stage);
    for (size_t Offset : {0u, 1u}) {
      SCOPED_TRACE(Offset);
      const auto Page = takeString(
          neverd_ir_view_json(Session, Entry, Stage, Offset, Offset ? 32 : 1));
      auto Parsed = llvm::json::parse(Page);
      ASSERT_TRUE(bool(Parsed)) << Page;
      const auto *Object = Parsed->getAsObject();
      ASSERT_TRUE(Object);
      EXPECT_EQ(Object->getBoolean("complete"), Offset != 0);
      EXPECT_EQ(Object->getBoolean("partial"), true);
      EXPECT_FALSE(Object->get("left_out"));
    }
  };
  Check("fast-preview");
  Check("fast-local");
  ASSERT_TRUE(neverd::sdk::toSession(Session)->FastView);
  EXPECT_FALSE(neverd::sdk::toSession(Session)->FastView->Complete);
  ASSERT_EQ(neverd_prepare_fast_view(Session), 1);
  Check("fast");
  Check("fast-bounded");
}

TEST_F(SessionCAPITest, FastPreviewDoesNotAnswerExactReads) {
  const auto Input = write("preview.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const uint64_t Entry = neverd_session_entry_addr(Session);
  const auto Page = [&](const char *Stage, size_t Offset = 0) {
    return takeString(neverd_ir_view_json(Session, Entry, Stage, Offset, 32));
  };
  const auto Miss = Page("fast-bounded");
  ASSERT_NE(Miss.find("needs_full_fast_analysis"), std::string::npos);
  EXPECT_EQ(neverd_prepare_function_view(Session, Entry, "fast-preview"), 1);
  const auto Preview = Page("fast-preview");
  auto Parsed = llvm::json::parse(Preview);
  ASSERT_TRUE(bool(Parsed)) << Preview;
  const auto *Object = Parsed->getAsObject();
  ASSERT_TRUE(Object);
  EXPECT_FALSE(Object->get("partial"));
  EXPECT_EQ(Object->getBoolean("function_only"), true);
  EXPECT_NE(Preview.find("return 7;"), std::string::npos);
  EXPECT_NE(Page("fast-preview", 1).find("return 7;"), std::string::npos);
  EXPECT_EQ(Page("fast-bounded"), Miss);
  auto &View = *neverd::sdk::toSession(Session)->FastView;
  EXPECT_FALSE(View.Complete);
  EXPECT_TRUE(View.ByEntry.empty());
  const auto Local = Page("fast-local");
  EXPECT_EQ(Local.find("function_only"), std::string::npos);
  EXPECT_NE(Local.find("return 7;"), std::string::npos);
  const auto Exact = Page("fast");
  EXPECT_EQ(Exact.find("function_only"), std::string::npos);
  EXPECT_EQ(Page("fast-bounded"), Exact);
  EXPECT_EQ(Page("fast-preview"), Preview);
  EXPECT_EQ(Page("fast"), Exact);
}

TEST_F(SessionCAPITest, FastPreviewStopsBeforeAnExpensiveLocalRead) {
  // The summary fits. Re-reading the body to print the text exhausts
  // the same allowance, so no partial listing is published.
  std::string Body(neverd::fast::limits::kMaxPreviewInstructions / 2, '\x90');
  Body.append("\xb8\x09\x00\x00\x00\xc3", 6);
  const auto Input =
      write("long-body.elf", makeNativeELF(false, 0x400000, {}, Body));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const uint64_t Entry = neverd_session_entry_addr(Session);
  const auto Page = [&](const char *Stage) {
    return takeString(neverd_ir_view_json(Session, Entry, Stage, 0, 32));
  };
  const auto Miss = Page("fast-preview");
  EXPECT_NE(Miss.find("needs_full_fast_analysis"), std::string::npos);
  EXPECT_EQ(Miss.find("\"text\""), std::string::npos);
  const auto &View = neverd::sdk::toSession(Session)->FastView;
  ASSERT_TRUE(View);
  EXPECT_FALSE(View->Complete);
  EXPECT_TRUE(View->ByEntry.empty());
  EXPECT_TRUE(View->Local.Output.Functions.empty());
  EXPECT_NE(Page("fast-local").find("return 9;"), std::string::npos);
  EXPECT_EQ(Page("fast-preview"), Miss);
  EXPECT_NE(Page("fast-local").find("return 9;"), std::string::npos);
}

TEST_F(SessionCAPITest, PreviewMissesExpireWithoutBlockingOtherReads) {
  // The two preview walks share one budget. An independent page has
  // enough room for the same 32-bit sum.
  std::string Body(neverd::fast::limits::kMaxPreviewInstructions / 2, '\x90');
  Body.append("\x8d\x47\x07\xc3", 4);
  constexpr size_t Capacity =
      neverd::fast::limits::kMaxIndependentViewFunctions;
  std::string Code;
  for (size_t I = 0; I <= Capacity; ++I)
    Code += Body;
  const auto Input =
      write("preview-switch.elf", makeNativeELF(false, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  const auto Address = [&](size_t I) {
    return neverd_session_entry_addr(Session) + I * Body.size();
  };
  for (size_t I = 0; I <= Capacity; ++I)
    if (neverd_func_find_by_addr(Session, Address(I)) < 0)
      ASSERT_EQ(neverd_func_create(Session, Address(I)), 0);

  const auto Preview = [&](size_t I, size_t Offset = 0) {
    return takeString(
        neverd_ir_view_json(Session, Address(I), "fast-preview", Offset, 8));
  };
  std::vector<std::string> Misses;
  for (size_t I = 0; I < Capacity; ++I) {
    Misses.push_back(Preview(I));
    ASSERT_NE(Misses.back().find("needs_full_fast_analysis"),
              std::string::npos);
  }
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_TRUE(State.FastView);
  ASSERT_TRUE(State.FastView->Reader);
  State.FastView->Reader.reset();
  for (size_t I = 0; I < Capacity; ++I)
    EXPECT_EQ(Preview(I, 1), Misses[I]);
  EXPECT_FALSE(State.FastView->Reader);
  ASSERT_NE(Preview(Capacity).find("needs_full_fast_analysis"),
            std::string::npos);
  State.FastView->Reader.reset();
  EXPECT_EQ(Preview(1), Misses[1]);
  EXPECT_FALSE(State.FastView->Reader);
  EXPECT_EQ(Preview(0), Misses[0]);
  EXPECT_TRUE(State.FastView->Reader);

  const auto Exact = takeString(
      neverd_ir_view_json(Session, Address(0), "fast-bounded", 0, 8));
  EXPECT_NE(Exact.find("instruction_anchors"), std::string::npos) << Exact;
  EXPECT_FALSE(State.FastView->Complete);
  EXPECT_EQ(Preview(0), Misses[0]);

  // Shorten the function to a single return. The old miss no longer applies.
  neverd_byte_patch_options_v1 Patch{};
  Patch.struct_size = sizeof(Patch);
  Patch.address = Address(0);
  Patch.kind = "bytes";
  Patch.bytes = "c3";
  ASSERT_FALSE(takeString(neverd_byte_patch_apply(Session, &Patch)).empty());
  EXPECT_NE(Preview(0).find("instruction_anchors"), std::string::npos);
  ASSERT_EQ(neverd_byte_patch_revert(Session, Address(0), 1), 0);
  EXPECT_EQ(Preview(0), Misses[0]);
}

TEST_F(SessionCAPITest, RepeatedBoundedMissDoesNotReadTheBodyAgain) {
  // Returning 7 needs the caller's result width. The second entry
  // computes a 32-bit sum whose width needs no caller.
  const std::string Constant("\xb8\x07\x00\x00\x00\xc3", 6);
  const std::string Sum("\x8d\x47\x07\xc3", 4);
  const auto Input =
      write("fast-miss.elf", makeNativeELF(false, 0x400000, Sum, Constant));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  const uint64_t First = neverd_session_entry_addr(Session);
  const uint64_t Next = First + Constant.size();
  if (neverd_func_find_by_addr(Session, Next) < 0)
    ASSERT_EQ(neverd_func_create(Session, Next), 0);
  const auto Page = [&](uint64_t Entry, size_t Offset = 0) {
    return takeString(
        neverd_ir_view_json(Session, Entry, "fast-bounded", Offset, 8));
  };

  const auto Miss = Page(First);
  ASSERT_NE(Miss.find("needs_full_fast_analysis"), std::string::npos);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_TRUE(State.FastView);
  ASSERT_TRUE(State.FastView->Reader);
  // Discard the index so a second read of the body would be observable.
  State.FastView->Reader.reset();
  EXPECT_EQ(Page(First, 1), Miss);
  EXPECT_FALSE(State.FastView->Reader);
  EXPECT_FALSE(State.FastView->Complete);
  EXPECT_NE(Page(Next).find("instruction_anchors"), std::string::npos);
  EXPECT_EQ(Page(First), Miss);
  EXPECT_NE(takeString(neverd_fast_decompile_function(Session, First))
                .find("return 7;"),
            std::string::npos);

  // The declaration now supplies the missing width without reading
  // callers. A whole read must give the same page.
  ASSERT_EQ(
      neverd_func_edit(Session, First, R"J({"type":"int known(int v)"})J"), 0);
  const auto Known = Page(First);
  EXPECT_NE(Known.find("instruction_anchors"), std::string::npos);
  EXPECT_FALSE(State.FastView->Complete);
  ASSERT_EQ(neverd_prepare_fast_view(Session), 1);
  EXPECT_EQ(Page(First), Known);
}

TEST_F(SessionCAPITest, BoundedMissesSurviveSwitchingEntriesAndExpire) {
  // Independent views need the caller to choose a width for these results.
  const std::string Body("\xb8\x07\x00\x00\x00\xc3", 6);
  const size_t Capacity = neverd::fast::limits::kMaxIndependentViewFunctions;
  std::string Code;
  for (size_t I = 0; I <= Capacity; ++I)
    Code += Body;
  const auto Input =
      write("fast-switch.elf", makeNativeELF(false, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  const auto Address = [&](size_t I) {
    return neverd_session_entry_addr(Session) + I * Body.size();
  };
  for (size_t I = 0; I <= Capacity; ++I)
    if (neverd_func_find_by_addr(Session, Address(I)) < 0)
      ASSERT_EQ(neverd_func_create(Session, Address(I)), 0);

  const auto Page = [&](size_t I) {
    return takeString(
        neverd_ir_view_json(Session, Address(I), "fast-bounded", 0, 8));
  };
  std::vector<std::string> Misses;
  for (size_t I = 0; I < Capacity; ++I) {
    Misses.push_back(Page(I));
    ASSERT_NE(Misses.back().find("needs_full_fast_analysis"),
              std::string::npos);
  }
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_TRUE(State.FastView);
  ASSERT_TRUE(State.FastView->Reader);
  // Rebuilding the reader would disclose a second walk, even if the
  // public result were identical.
  State.FastView->Reader.reset();
  for (size_t I = 0; I < Capacity; ++I)
    EXPECT_EQ(Page(I), Misses[I]);
  EXPECT_FALSE(State.FastView->Reader);

  ASSERT_NE(Page(Capacity).find("needs_full_fast_analysis"), std::string::npos);
  State.FastView->Reader.reset();
  EXPECT_EQ(Page(1), Misses[1]);
  EXPECT_FALSE(State.FastView->Reader);
  EXPECT_EQ(Page(0), Misses[0]);
  EXPECT_TRUE(State.FastView->Reader);
  EXPECT_FALSE(State.FastView->Complete);

  // Changing the facts invalidates even a recent negative result.
  ASSERT_EQ(neverd_func_edit(Session, Address(Capacity),
                             R"J({"type":"int specified(int n)"})J"),
            0);
  const auto Known = Page(Capacity);
  ASSERT_NE(Known.find("instruction_anchors"), std::string::npos) << Known;
  ASSERT_EQ(neverd_prepare_fast_view(Session), 1);
  EXPECT_EQ(Page(Capacity), Known);
  EXPECT_NE(Page(0).find("instruction_anchors"), std::string::npos);
}

TEST_F(SessionCAPITest, APreparedFastViewPagesEachFunctionWithoutReading) {
  // Without an image nothing is read ahead.
  EXPECT_EQ(neverd_prepare_fast_view(Session), 0);
  EXPECT_EQ(takeString(neverd_last_error(Session)), "no binary loaded");
  const auto Input = write("fast-prepared.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const uint64_t Entry = 0x400000 + sizeof(llvm::object::ELF64LE::Ehdr) +
                         sizeof(llvm::object::ELF64LE::Phdr);
  ASSERT_EQ(neverd_prepare_fast_view(Session), 1)
      << takeString(neverd_last_error(Session));
  const auto *View = neverd::sdk::toSession(Session)->FastView.get();
  ASSERT_TRUE(View);
  EXPECT_TRUE(View->Complete);
  const auto *Read = View->Pages.Output.Functions.data();
  EXPECT_TRUE(View->ByEntry.empty());
  EXPECT_TRUE(View->LineStarts.empty());
  ASSERT_FALSE(View->Pages.Output.Functions.empty());
  EXPECT_EQ(Read->Entry, Entry);
  ASSERT_FALSE(View->Pages.Maps.empty());
  EXPECT_FALSE(View->Pages.Maps.front().Positions.empty());
  // The bounded page, which needs the whole read without it
  // (BoundedFastMissLeavesTheWholeImageReadAvailable), is paged from what
  // was read, as the whole read's page is.
  const auto Page =
      takeString(neverd_ir_view_json(Session, Entry, "fast-bounded", 0, 8));
  auto Parsed = llvm::json::parse(Page);
  ASSERT_TRUE(bool(Parsed));
  EXPECT_EQ(Parsed->getAsObject()->getString("mapping_status"),
            "instruction_anchors");
  EXPECT_NE(Page.find("return 7;"), std::string::npos) << Page;
  EXPECT_EQ(Page,
            takeString(neverd_ir_view_json(Session, Entry, "fast", 0, 8)));
  ASSERT_EQ(Parsed->getAsObject()->getBoolean("complete"), true);
  EXPECT_TRUE(View->LineStarts.empty());

  // A narrow request needs offsets. Rejoining those slices gives the
  // original text, and the index can also answer the original request.
  auto Head = llvm::json::parse(
      takeString(neverd_ir_view_json(Session, Entry, "fast", 0, 1)));
  ASSERT_TRUE(bool(Head));
  ASSERT_EQ(Head->getAsObject()->getInteger("next_offset"), 1);
  EXPECT_EQ(View->LineStarts.size(), 1u);
  auto Tail = llvm::json::parse(
      takeString(neverd_ir_view_json(Session, Entry, "fast-bounded", 1, 8)));
  ASSERT_TRUE(bool(Tail));
  ASSERT_EQ(Tail->getAsObject()->getBoolean("complete"), true);
  const auto First = Head->getAsObject()->getString("text");
  const auto Rest = Tail->getAsObject()->getString("text");
  ASSERT_TRUE(First && Rest);
  EXPECT_EQ(Parsed->getAsObject()->getString("text"),
            First->str() + Rest->str());
  EXPECT_EQ(Page,
            takeString(neverd_ir_view_json(Session, Entry, "fast", 0, 8)));
  // Asked again, the view answers as it is, not read a second time.
  ASSERT_EQ(neverd_prepare_fast_view(Session), 1);
  ASSERT_EQ(neverd::sdk::toSession(Session)->FastView.get(), View);
  EXPECT_EQ(View->Pages.Output.Functions.data(), Read);
  // A new name is read again, ahead of the page that shows it.
  const std::string Name = takeString(neverd_func_name(Session, 0));
  ASSERT_EQ(neverd_rename_func(Session, Name.c_str(), "renamed_entry"), 0);
  ASSERT_EQ(neverd_prepare_fast_view(Session), 1);
  ASSERT_TRUE(neverd::sdk::toSession(Session)->FastView);
  EXPECT_TRUE(neverd::sdk::toSession(Session)->FastView->Complete);
  EXPECT_TRUE(neverd::sdk::toSession(Session)->FastView->LineStarts.empty());
  EXPECT_NE(
      takeString(neverd_ir_view_json(Session, Entry, "fast-bounded", 0, 8))
          .find("renamed_entry"),
      std::string::npos);
}

TEST_F(SessionCAPITest, LocalFastReadsShareTheIndexAndKeepPreparedPages) {
  const std::string Second("\xb8\x08\x00\x00\x00\xc3", 6);
  const auto Input =
      write("local-index.elf", makeNativeELF(false, 0x400000, Second));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  const uint64_t First = neverd_session_entry_addr(Session);
  const uint64_t Next = First + Second.size();
  if (neverd_func_find_by_addr(Session, Next) < 0)
    ASSERT_EQ(neverd_func_create(Session, Next), 0);
  const auto local = [&](uint64_t Entry) {
    return takeString(neverd_fast_decompile_function(Session, Entry));
  };
  const auto page = [&](uint64_t Entry, const char *Kind) {
    return takeString(neverd_ir_view_json(Session, Entry, Kind, 0, 32));
  };
  auto &State = *neverd::sdk::toSession(Session);
  const auto Seven = local(First);
  ASSERT_NE(Seven.find("return 7;"), std::string::npos);
  const auto View = State.FastView;
  ASSERT_TRUE(View);
  ASSERT_TRUE(View->Reader);
  EXPECT_FALSE(View->Complete);
  EXPECT_NE(page(Next, "fast-local").find("return 8;"), std::string::npos);
  EXPECT_EQ(State.FastView, View);
  EXPECT_EQ(neverd_fast_decompile_function(Session, Next + 1), nullptr);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("no listed function"),
            std::string::npos);
  EXPECT_EQ(local(First), Seven);
  EXPECT_EQ(State.FastView, View);
  EXPECT_FALSE(View->Complete);

  ASSERT_EQ(neverd_prepare_fast_view(Session), 1);
  ASSERT_TRUE(State.FastView->Complete);
  const auto *Prepared = State.FastView->Pages.Output.Functions.data();
  const auto Exact = page(First, "fast-bounded");
  EXPECT_NE(local(Next).find("return 8;"), std::string::npos);
  EXPECT_NE(page(Next, "fast-local").find("return 8;"), std::string::npos);
  EXPECT_EQ(page(First, "fast-bounded"), Exact);
  EXPECT_EQ(State.FastView->Pages.Output.Functions.data(), Prepared);

  ASSERT_EQ(neverd_rename_addr(Session, Next, "eight"), 0);
  EXPECT_NE(local(Next).find("eight("), std::string::npos);
  EXPECT_NE(State.FastView, View);
  EXPECT_EQ(local(First), Seven);
  EXPECT_NE(local(Next).find("eight("), std::string::npos);
  neverd_byte_patch_options_v1 Patch{};
  Patch.struct_size = sizeof(Patch);
  Patch.address = Next + 1;
  Patch.kind = "bytes";
  Patch.bytes = "09";
  ASSERT_FALSE(takeString(neverd_byte_patch_apply(Session, &Patch)).empty());
  EXPECT_NE(local(Next).find("return 9;"), std::string::npos);
}

TEST_F(SessionCAPITest, BoundedFastPagesRemainAvailableAfterCacheEviction) {
  constexpr size_t Capacity =
      neverd::fast::limits::kMaxIndependentViewFunctions;
  // add w0, w0, #7; ret, at consecutive, explicitly listed entries: how wide
  // a result of it is needs no caller, as that of a number alone does.
  const std::string Leaf("\x00\x1c\x00\x11\xc0\x03\x5f\xd6", 8);
  std::string Bodies;
  for (size_t I = 0; I <= Capacity; ++I)
    Bodies += Leaf;
  const auto Input =
      write("fast-pages.elf", makeNativeELF(true, 0x400000, {}, Bodies));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  const uint64_t First = neverd_session_entry_addr(Session);
  for (size_t I = 0; I <= Capacity; ++I) {
    const uint64_t Entry = First + I * Leaf.size();
    if (neverd_func_find_by_addr(Session, Entry) < 0)
      ASSERT_EQ(neverd_func_create(Session, Entry), 0);
  }
  const auto page = [&](uint64_t Entry) {
    return takeString(
        neverd_ir_view_json(Session, Entry, "fast-bounded", 0, 16));
  };
  const std::string FirstPage = page(First);
  for (size_t I = 1; I <= Capacity; ++I)
    ASSERT_NE(page(First + I * Leaf.size()).find(" + 7;"), std::string::npos);
  const auto &View = *neverd::sdk::toSession(Session)->FastView;
  EXPECT_FALSE(View.Complete);
  EXPECT_EQ(View.ByEntry.size(), Capacity);
  EXPECT_FALSE(View.ByEntry.count(First));
  EXPECT_EQ(View.LineStarts.size(), Capacity);
  EXPECT_EQ(page(First), FirstPage);
}

TEST_F(SessionCAPITest, FastViewTracksWhetherACalleeReturns) {
  // Save lr, call a leaf, add one to its result, restore lr and return.
  const std::string Caller("\xfd\x7b\xbf\xa9\x04\x00\x00\x94\x00\x04\x00\x11"
                           "\xfd\x7b\xc1\xa8\xc0\x03\x5f\xd6",
                           20);
  const std::string Leaf("\xe0\x00\x80\x52\xc0\x03\x5f\xd6", 8);
  const auto Input =
      write("fast-callee.elf", makeNativeELF(true, 0x400000, Leaf, Caller));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  const uint64_t Entry = neverd_session_entry_addr(Session);
  const uint64_t Callee = Entry + Caller.size();
  if (neverd_func_find_by_addr(Session, Callee) < 0)
    ASSERT_EQ(neverd_func_create(Session, Callee), 0);
  const auto page = [&] {
    return takeString(neverd_ir_view_json(Session, Entry, "fast", 0, 32));
  };
  const auto Returning = page();
  ASSERT_NE(Returning.find(" + 1;"), std::string::npos);
  ASSERT_EQ(neverd_func_edit(Session, Callee, R"({"noreturn":true})"), 0);
  const auto Stopping = page();
  EXPECT_NE(Stopping.find("does not return"), std::string::npos);
  EXPECT_EQ(Stopping.find(" + 1;"), std::string::npos);
  EXPECT_EQ(Stopping.find("0x400080"), std::string::npos);
  ASSERT_EQ(neverd_func_edit(Session, Callee, R"({"noreturn":null})"), 0);
  EXPECT_EQ(page(), Returning);
}

TEST_F(SessionCAPITest, FastViewKeepsItsTextUntilTheBytesOrNamesChange) {
  // The fast text reads the image's bytes and the listed names alone: the
  // default pipeline selecting a function keeps it, and a rename or a patch
  // of the bytes reads it again.
  const auto Input = write("fast-kept.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const uint64_t Entry = 0x400000 + sizeof(llvm::object::ELF64LE::Ehdr) +
                         sizeof(llvm::object::ELF64LE::Phdr);
  auto &State = *neverd::sdk::toSession(Session);
  const auto text = [&] {
    auto Page = llvm::json::parse(
        takeString(neverd_ir_view_json(Session, Entry, "fast", 0, 2048)));
    if (!Page) {
      llvm::consumeError(Page.takeError());
      return std::string();
    }
    return Page->getAsObject()->getString("text").value_or("").str();
  };
  EXPECT_NE(text().find("return 7;"), std::string::npos);
  const void *Kept = neverd::sdk::SessionTestAccess::fastView(State);
  ASSERT_NE(Kept, nullptr);
  // The function's full analysis, which records its extent and moves the
  // function list's revision, and its selection again.
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1)
      << takeString(neverd_last_error(Session));
  neverd::sdk::SessionTestAccess::selectFunction(State, Entry);
  EXPECT_NE(text().find("return 7;"), std::string::npos);
  EXPECT_EQ(neverd::sdk::SessionTestAccess::fastView(State), Kept);
  // A rename is in its heading.
  ASSERT_EQ(neverd_rename_addr(Session, Entry, "seven"), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_NE(text().find("seven("), std::string::npos) << text();
  // mov $8, %eax: the text says what the bytes do now.
  neverd_byte_patch_options_v1 Patch{};
  Patch.struct_size = sizeof(Patch);
  Patch.address = Entry + 1;
  Patch.kind = "bytes";
  Patch.bytes = "08";
  ASSERT_FALSE(takeString(neverd_byte_patch_apply(Session, &Patch)).empty())
      << takeString(neverd_last_error(Session));
  const std::string Patched = text();
  EXPECT_NE(Patched.find("return 8;"), std::string::npos) << Patched;
  EXPECT_EQ(Patched.find("return 7;"), std::string::npos) << Patched;
}

TEST_F(SessionCAPITest, FastKernelSingleReadsShareOnlyTheInventory) {
  std::string Code(16, '\0');
  using llvm::support::endian::write32le;
  write32le(Code.data(), 0x528000e0); // mov w0, #7
  write32le(Code.data() + 4, 0xd65f03c0);
  write32le(Code.data() + 8, 0x52800120); // mov w0, #9
  write32le(Code.data() + 12, 0xd65f03c0);
  auto Image = makeDataELF("data", Code);
  llvm::support::endian::write16le(Image.data() + 18, llvm::ELF::EM_AARCH64);
  const auto Input = write("arm64-kernel-inventory.elf", Image);
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  State.Img.Entry = DataELFEntry;
  State.Img.AArch64LinuxKernel =
      std::make_shared<neverd::AArch64LinuxKernelMetadata>();
  State.Img.Symbols.clear();
  for (unsigned I : {0u, 1u}) {
    auto F = neverd::Symbol::makeFunc(DataELFEntry + I * 8, 8);
    F.Name = I ? "second_leaf" : "first_leaf";
    F.Origin = neverd::NameOrigin::Stated;
    State.Img.Symbols.push_back(std::move(F));
  }
  const auto read = [&](uint64_t Offset) {
    return takeString(
        neverd_fast_decompile_function(Session, DataELFEntry + Offset));
  };
  const auto First = read(0);
  ASSERT_NE(First.find("first_leaf("), std::string::npos) << First;
  const auto Kept = State.FastView;
  ASSERT_TRUE(Kept);
  ASSERT_TRUE(Kept->Reader);
  const auto Second = read(8);
  EXPECT_NE(Second.find("second_leaf("), std::string::npos) << Second;
  EXPECT_EQ(First, read(0));
  EXPECT_EQ(Kept, State.FastView);
  EXPECT_FALSE(Kept->Complete);
  EXPECT_TRUE(Kept->Pages.Output.Functions.empty());

  ASSERT_EQ(neverd_rename_addr(Session, DataELFEntry, "renamed_leaf"), 0);
  const auto Renamed = read(0);
  EXPECT_NE(Renamed.find("renamed_leaf("), std::string::npos) << Renamed;
  EXPECT_NE(Kept, State.FastView);
  neverd_byte_patch_options_v1 Patch{};
  Patch.struct_size = sizeof(Patch);
  Patch.address = DataELFEntry;
  Patch.kind = "bytes";
  Patch.bytes = "c0"; // mov w0, #6
  ASSERT_FALSE(takeString(neverd_byte_patch_apply(Session, &Patch)).empty())
      << takeString(neverd_last_error(Session));
  const auto Patched = read(0);
  EXPECT_NE(Patched.find("return 6;"), std::string::npos) << Patched;
  EXPECT_EQ(Second, read(8));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  EXPECT_FALSE(State.FastView);
}

TEST_F(SessionCAPITest, StringsTakeTheLiteralsSymbolsSpell) {
  // A return, then L"SA" and "%d\n" among the code under the names MSVC
  // gives them, as ntoskrnl keeps its literals in PAGE and INIT.
  std::string Code("\xc3", 1);
  const uint64_t Wide = Code.size();
  Code += std::string("S\0A\0\0\0", 6);
  const uint64_t Narrow = Code.size();
  Code += std::string("%d\n\0", 4);
  const std::string WideName = "??_C@_15OHIPBLFN@?$AAS?$AAA@";
  const std::string NarrowName = "??_C@_03HMFOOINA@?$CFd?6@";
  const auto Input =
      write("literals.elf",
            makeSymbolsELF(Code, {{WideName, Wide}, {NarrowName, Narrow}}));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const uint64_t Entry = 0x400000 + sizeof(llvm::object::ELF64LE::Ehdr) +
                         sizeof(llvm::object::ELF64LE::Phdr);
  const auto Hex = [](uint64_t Value) { return "0x" + llvm::utohexstr(Value); };
  // Code holds both, and "SA" is shorter than a scan looks for; the symbols
  // say they are text.
  const std::string WideRow = "{\"addr\":\"" + Hex(Entry + Wide) +
                              "\",\"chars\":2,\"encoding\":\"utf-16le\","
                              "\"length\":4,\"literal\":true,"
                              "\"value\":\"SA\"}";
  const std::string NarrowRow = "{\"addr\":\"" + Hex(Entry + Narrow) +
                                "\",\"chars\":3,\"encoding\":\"ascii\","
                                "\"length\":3,\"literal\":true,"
                                "\"value\":\"%d\\n\"}";
  EXPECT_EQ(takeString(neverd_strings_ex_json(Session, nullptr)),
            "[" + WideRow + "," + NarrowRow + "]");
  // The symbol says they are text, whichever encodings a search reads.
  EXPECT_EQ(
      takeString(neverd_strings_ex_json(Session, R"({"encodings":["ascii"]})")),
      "[" + WideRow + "," + NarrowRow + "]");
  // The symbols spell the literals, until the user names one.
  const std::string Spelled = "{\"addr\":\"" + Hex(Entry + Wide) +
                              "\",\"literal\":true,\"name\":\"" + WideName +
                              "\",\"size\":0}";
  EXPECT_NE(takeString(neverd_data_symbols_json(Session)).find(Spelled),
            std::string::npos);
  ASSERT_EQ(neverd_rename_addr(Session, Entry + Wide, "kWide"), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_NE(takeString(neverd_data_symbols_json(Session))
                .find("{\"addr\":\"" + Hex(Entry + Wide) +
                      "\",\"name\":\"kWide\",\"size\":0}"),
            std::string::npos);
}

TEST_F(SessionCAPITest, DataSymbolPagesMatchTheFullList) {
  // Paging is the list neverd_data_symbols_json returns, one row at a time,
  // including a rename. A cursor past the end is an empty exhausted page.
  std::string Code("\xc3", 1);
  const uint64_t Wide = Code.size();
  Code += std::string("S\0A\0\0\0", 6);
  const uint64_t Narrow = Code.size();
  Code += std::string("%d\n\0", 4);
  const auto Input =
      write("literals-paged.elf",
            makeSymbolsELF(Code, {{"??_C@_15OHIPBLFN@?$AAS?$AAA@", Wide},
                                  {"??_C@_03HMFOOINA@?$CFd?6@", Narrow}}));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto compare = [&] {
    llvm::json::Array Rows;
    uint64_t Cursor = 0;
    bool Ended = false;
    for (int Guard = 0; Guard < 16 && !Ended; ++Guard) {
      const auto Text =
          takeString(neverd_data_symbols_page_json(Session, Cursor, 1));
      if (Text.empty()) {
        ADD_FAILURE() << takeString(neverd_last_error(Session));
        return;
      }
      auto Parsed = llvm::json::parse(Text);
      if (!Parsed) {
        ADD_FAILURE() << Text;
        return;
      }
      const auto *Page = Parsed->getAsObject();
      const auto *Symbols = Page ? Page->getArray("symbols") : nullptr;
      const auto *Next = Page ? Page->get("next") : nullptr;
      if (!Symbols || !Next || Symbols->size() > 1) {
        ADD_FAILURE() << Text;
        return;
      }
      for (const auto &Row : *Symbols)
        Rows.push_back(Row);
      if (Next->kind() == llvm::json::Value::Null) {
        Ended = true;
        break;
      }
      const auto Advanced = Next->getAsUINT64();
      if (!Advanced || *Advanced <= Cursor) {
        ADD_FAILURE() << Text;
        return;
      }
      Cursor = *Advanced;
    }
    if (!Ended) {
      ADD_FAILURE() << "data symbol pages did not end";
      return;
    }
    auto Full =
        llvm::json::parse(takeString(neverd_data_symbols_json(Session)));
    if (!Full) {
      ADD_FAILURE() << "data symbol list did not parse";
      return;
    }
    EXPECT_EQ(llvm::json::Value(std::move(Rows)), *Full);
  };
  compare();
  const uint64_t Entry = 0x400000 + sizeof(llvm::object::ELF64LE::Ehdr) +
                         sizeof(llvm::object::ELF64LE::Phdr);
  ASSERT_EQ(neverd_rename_addr(Session, Entry + Wide, "kWide"), 0)
      << takeString(neverd_last_error(Session));
  compare();
  const auto Past =
      takeString(neverd_data_symbols_page_json(Session, 1000000, 1));
  auto Exhausted = llvm::json::parse(Past);
  ASSERT_TRUE(static_cast<bool>(Exhausted)) << Past;
  const auto *Page = Exhausted->getAsObject();
  ASSERT_NE(Page, nullptr);
  const auto *Symbols = Page->getArray("symbols");
  ASSERT_NE(Symbols, nullptr);
  EXPECT_TRUE(Symbols->empty());
  const auto *Next = Page->get("next");
  ASSERT_NE(Next, nullptr);
  EXPECT_EQ(Next->kind(), llvm::json::Value::Null);
}

TEST_F(SessionCAPITest, SwitchTablesComeFromWholeProgramAnalysis) {
  // switch (x) on 0..3 through offsets from the table, as GCC lays out
  // position-independent code: cmp edi, 3; ja default; mov edi, edi;
  // lea rax, [rip + table]; movsxd rdx, [rax + rdi*4]; add rdx, rax;
  // jmp rdx; then the four cases and the default, `mov eax, N; ret` each.
  constexpr uint64_t Jump = DataELFEntry + 21, Cases = DataELFEntry + 23;
  std::string Code("\x83\xff\x03\x77\x2a\x89\xff\x48\x8d\x05", 10);
  const auto appendLE32 = [](std::string &Out, uint64_t Value) {
    for (unsigned I = 0; I < 4; ++I)
      Out.push_back(static_cast<char>(Value >> (8 * I)));
  };
  appendLE32(Code, DataELFData - (DataELFEntry + 14));
  Code.append("\x48\x63\x14\xb8\x48\x01\xc2\xff\xe2", 9);
  for (unsigned Value : {10u, 11u, 12u, 13u, 0xffffffffu}) {
    Code.push_back('\xb8');
    appendLE32(Code, Value);
    Code.push_back('\xc3');
  }
  std::string Table;
  for (unsigned Case = 0; Case < 4; ++Case)
    appendLE32(Table, Cases + 6 * Case - DataELFData);
  const auto Input = write("switch.elf", makeDataELF(Table, Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  // Tables come from the whole program's arbitrated analysis only.
  EXPECT_EQ(neverd_switches_json(Session, 0, 16), nullptr);
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  const auto Text = takeString(neverd_switches_json(Session, 0, 16));
  auto Parsed = llvm::json::parse(Text);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
  const auto *Switches = Parsed->getAsObject()->getArray("switches");
  ASSERT_TRUE(Switches && Switches->size() == 1) << Text;
  const auto &Switch = *(*Switches)[0].getAsObject();
  const auto hex = [](uint64_t Value) { return "0x" + llvm::utohexstr(Value); };
  EXPECT_EQ(Switch.getString("jump"), hex(Jump)) << Text;
  EXPECT_EQ(Switch.getString("table"), hex(DataELFData)) << Text;
  EXPECT_EQ(Switch.getString("form"), "table_relative") << Text;
  EXPECT_EQ(Switch.getInteger("entry_size"), 4) << Text;
  // A table the dispatch indexes directly has no index table.
  ASSERT_NE(Switch.get("index"), nullptr) << Text;
  EXPECT_TRUE(Switch.get("index")->getAsNull()) << Text;
  const auto *Targets = Switch.getArray("targets");
  ASSERT_TRUE(Targets && Targets->size() == 4) << Text;
  for (unsigned Case = 0; Case < 4; ++Case) {
    const auto &Target = *(*Targets)[Case].getAsArray();
    EXPECT_EQ(Target[0].getAsString(), hex(Cases + 6 * Case)) << Text;
    EXPECT_EQ(Target[1].getAsInteger(), Case) << Text;
    EXPECT_EQ(Target[2].getAsInteger(), Case) << Text;
  }
  // `movsxd` reads the table; `cmp edi, 3` is the bounds check's compare and
  // `ja` sends what the table does not cover to the default.
  const auto *Loads = Switch.getArray("loads");
  ASSERT_TRUE(Loads && Loads->size() == 1) << Text;
  EXPECT_EQ((*Loads)[0].getAsArray()->front().getAsString(),
            hex(DataELFEntry + 14))
      << Text;
  EXPECT_EQ((*Loads)[0].getAsArray()->back().getAsInteger(), 4) << Text;
  EXPECT_EQ(Switch.getString("guard"), hex(DataELFEntry)) << Text;
  EXPECT_EQ(Switch.getString("default"), hex(Cases + 6 * 4)) << Text;
}

TEST_F(SessionCAPITest, TwoLevelSwitchesPublishTheirIndexTable) {
  // MSVC's CRT classifies a character through a byte index table into an
  // RVA table of four cases and the default, both after the code:
  //   sub rsp, 28h; cmp cl, 20h; ja default; movzx eax, cl
  //   lea rdx, [rip + __ImageBase]
  //   movzx eax, byte ptr [rdx+rax+index]; mov ecx, [rdx+rax*4+table]
  //   add rcx, rdx; jmp rcx
  //   mov al, 1/2/3/5; add rsp, 28h; retn       (the cases)
  //   xor al, al; add rsp, 28h; retn            (the default)
  constexpr uint64_t Base = 0x140000000, Entry = Base + 0x1000;
  constexpr uint64_t Load = Entry + 0x13, Jump = Entry + 0x25,
                     Table = Entry + 0x4c, Index = Entry + 0x60;
  // The table slot each character selects: cases for 0..10 and 32, the
  // default for the rest.
  std::vector<uint8_t> Slots = {0, 1, 2, 0, 3, 1, 2, 3, 3, 1, 2};
  Slots.resize(32, 4);
  Slots.push_back(0);
  std::string Code;
  const auto bytes = [&](std::initializer_list<uint8_t> Bytes) {
    for (uint8_t Byte : Bytes)
      Code.push_back(static_cast<char>(Byte));
  };
  const auto le32 = [&](uint64_t Value) {
    for (unsigned I = 0; I < 4; ++I)
      Code.push_back(static_cast<char>(Value >> (8 * I)));
  };
  bytes({0x48, 0x83, 0xec, 0x28, 0x80, 0xf9, 0x20, 0x77, 0x3a, 0x0f, 0xb6, 0xc1,
         0x48, 0x8d, 0x15});
  le32(Base - Load);
  bytes({0x0f, 0xb6, 0x84, 0x02});
  le32(Index - Base);
  bytes({0x8b, 0x8c, 0x82});
  le32(Table - Base);
  bytes({0x48, 0x03, 0xca});
  ASSERT_EQ(Entry + Code.size(), Jump);
  bytes({0xff, 0xe1});
  std::vector<uint64_t> Targets;
  for (uint8_t Value : {1, 2, 3, 5}) {
    Targets.push_back(Entry + Code.size());
    bytes({0xb0, Value, 0x48, 0x83, 0xc4, 0x28, 0xc3});
  }
  Targets.push_back(Entry + Code.size());
  bytes({0x32, 0xc0, 0x48, 0x83, 0xc4, 0x28, 0xc3, 0xcc, 0xcc});
  ASSERT_EQ(Entry + Code.size(), Table);
  for (uint64_t Target : Targets)
    le32(Target - Base);
  ASSERT_EQ(Entry + Code.size(), Index);
  for (uint8_t Slot : Slots)
    Code.push_back(static_cast<char>(Slot));
  const auto Input = write("two-level.exe", makePE64(Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  const auto Text = takeString(neverd_switches_json(Session, 0, 16));
  auto Parsed = llvm::json::parse(Text);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
  const auto *Switches = Parsed->getAsObject()->getArray("switches");
  ASSERT_TRUE(Switches && Switches->size() == 1) << Text;
  const auto &Switch = *(*Switches)[0].getAsObject();
  const auto hex = [](uint64_t Value) { return "0x" + llvm::utohexstr(Value); };
  EXPECT_EQ(Switch.getString("jump"), hex(Jump)) << Text;
  EXPECT_EQ(Switch.getString("load"), hex(Load)) << Text;
  // The table the index selects a slot of stores image-relative targets.
  EXPECT_EQ(Switch.getString("table"), hex(Table)) << Text;
  EXPECT_EQ(Switch.getString("form"), "image_relative") << Text;
  EXPECT_EQ(Switch.getInteger("entry_size"), 4) << Text;
  EXPECT_EQ(Switch.getInteger("stride"), 4) << Text;
  const auto *IndexTable = Switch.getObject("index");
  ASSERT_TRUE(IndexTable) << Text;
  EXPECT_EQ(IndexTable->getString("table"), hex(Index)) << Text;
  EXPECT_EQ(IndexTable->getInteger("entry_size"), 1) << Text;
  EXPECT_EQ(IndexTable->getInteger("stride"), 1) << Text;
  EXPECT_EQ(IndexTable->getInteger("entries"),
            static_cast<int64_t>(Slots.size()))
      << Text;
  // Every character's target, the character, and the slot its index entry
  // holds, so slots repeat.
  const auto *Cases = Switch.getArray("targets");
  ASSERT_TRUE(Cases && Cases->size() == Slots.size()) << Text;
  for (size_t K = 0; K < Slots.size(); ++K) {
    const auto &Case = *(*Cases)[K].getAsArray();
    EXPECT_EQ(Case[0].getAsString(), hex(Targets[Slots[K]])) << K << Text;
    EXPECT_EQ(Case[1].getAsInteger(), static_cast<int64_t>(K)) << Text;
    EXPECT_EQ(Case[2].getAsInteger(), Slots[K]) << K << Text;
  }
  // The two instructions that read the tables, each with its width; where
  // the bounds check sends a character past the index table; and the compare
  // that check tests.
  const auto *Loads = Switch.getArray("loads");
  ASSERT_TRUE(Loads && Loads->size() == 2) << Text;
  EXPECT_EQ((*Loads)[0].getAsArray()->front().getAsString(), hex(Load)) << Text;
  EXPECT_EQ((*Loads)[0].getAsArray()->back().getAsInteger(), 1) << Text;
  EXPECT_EQ((*Loads)[1].getAsArray()->front().getAsString(), hex(Load + 8))
      << Text;
  EXPECT_EQ((*Loads)[1].getAsArray()->back().getAsInteger(), 4) << Text;
  EXPECT_EQ(Switch.getString("default"), hex(Targets.back())) << Text;
  EXPECT_EQ(Switch.getString("guard"), hex(Entry + 4)) << Text;
}

TEST_F(SessionCAPITest, Win64VariadicFunctionsTakeTheirHomedArguments) {
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // An MSVC-style variadic function spills its variadic argument registers
  // to their home slots and passes a pointer to the first of them on as its
  // va_list, which a helper walks on into the caller's stack arguments. The
  // second holds that pointer in RSI, which Win64 preserves, across another
  // call first, as MSVC's printf does:
  //   caller(n):  return variadic(n, 1, 2, 3, 4, 5)     // 4 and 5 on the
  //                    + held(n, 1, 2, 3, 4, 5) - n;    // stack
  //   variadic(n, ...):
  //     mov [rsp+10h], rdx; mov [rsp+18h], r8; mov [rsp+20h], r9
  //     sub rsp, 28h; lea rdx, [rsp+38h]; call walk; add rsp, 28h; retn
  //   held(n, ...):
  //     mov [rsp+10h], rdx; mov [rsp+18h], r8; mov [rsp+20h], r9
  //     push rsi; push rdi; sub rsp, 28h; mov rdi, rcx; lea rsi, [rsp+48h]
  //     call nothing; mov rdx, rsi; mov rcx, rdi; call walk
  //     add rsp, 28h; pop rdi; pop rsi; retn
  //   walk(n, va): return n + va[0] + 2*va[1] + 3*va[2] + 4*va[3] + 5*va[4];
  constexpr uint64_t Base = 0x140000000, Text = Base + 0x1000;
  std::string Code;
  const auto bytes = [&](llvm::StringRef Hex) { Code += llvm::fromHex(Hex); };
  const auto align = [&] {
    while (Code.size() % 16)
      Code.push_back('\xcc');
  };
  const auto passOneToFive = [&] {
    bytes("48c744242805000000"); // mov qword ptr [rsp+28h], 5
    bytes("48c744242004000000"); // mov qword ptr [rsp+20h], 4
    bytes("41b903000000");       // mov r9d, 3
    bytes("41b802000000");       // mov r8d, 2
    bytes("ba01000000");         // mov edx, 1
  };
  bytes("5356");     // push rbx; push rsi
  bytes("4883ec38"); // sub rsp, 38h
  bytes("4889cb");   // mov rbx, rcx
  passOneToFive();
  const size_t CallVariadic = Code.size();
  bytes("e800000000"); // call variadic
  bytes("4889c6");     // mov rsi, rax
  passOneToFive();
  bytes("4889d9"); // mov rcx, rbx
  const size_t CallHeld = Code.size();
  bytes("e800000000"); // call held
  bytes("4801f0");     // add rax, rsi
  bytes("4829d8");     // sub rax, rbx
  bytes("4883c438");   // add rsp, 38h
  bytes("5e5bc3");     // pop rsi; pop rbx; retn
  align();
  const size_t Variadic = Code.size();
  bytes("4889542410"); // mov [rsp+10h], rdx
  bytes("4c89442418"); // mov [rsp+18h], r8
  bytes("4c894c2420"); // mov [rsp+20h], r9
  bytes("4883ec28");   // sub rsp, 28h
  bytes("488d542438"); // lea rdx, [rsp+38h]
  const size_t CallWalk = Code.size();
  bytes("e800000000"); // call walk
  bytes("4883c428c3"); // add rsp, 28h; retn
  align();
  const size_t Held = Code.size();
  bytes("4889542410"); // mov [rsp+10h], rdx
  bytes("4c89442418"); // mov [rsp+18h], r8
  bytes("4c894c2420"); // mov [rsp+20h], r9
  bytes("5657");       // push rsi; push rdi
  bytes("4883ec28");   // sub rsp, 28h
  bytes("4889cf");     // mov rdi, rcx
  bytes("488d742448"); // lea rsi, [rsp+48h]
  const size_t CallNothing = Code.size();
  bytes("e800000000"); // call nothing
  bytes("4889f2");     // mov rdx, rsi
  bytes("4889f9");     // mov rcx, rdi
  const size_t HeldCallsWalk = Code.size();
  bytes("e800000000"); // call walk
  bytes("4883c428");   // add rsp, 28h
  bytes("5f5ec3");     // pop rdi; pop rsi; retn
  align();
  const size_t Nothing = Code.size();
  bytes("31c0c3"); // xor eax, eax; retn
  align();
  const size_t Walk = Code.size();
  bytes("4889c8");   // mov rax, rcx
  bytes("480302");   // add rax, [rdx]
  bytes("4c8b4208"); // mov r8, [rdx+8]
  bytes("4a8d0440"); // lea rax, [rax+r8*2]
  bytes("4c8b4210"); // mov r8, [rdx+10h]
  bytes("4f8d0440"); // lea r8, [r8+r8*2]
  bytes("4c01c0");   // add rax, r8
  bytes("4c8b4218"); // mov r8, [rdx+18h]
  bytes("4a8d0480"); // lea rax, [rax+r8*4]
  bytes("4c8b4220"); // mov r8, [rdx+20h]
  bytes("4f8d0480"); // lea r8, [r8+r8*4]
  bytes("4c01c0");   // add rax, r8
  bytes("c3");       // retn
  const auto patchCall = [&](size_t Call, size_t Target) {
    const auto Displacement = static_cast<uint32_t>(
        static_cast<int64_t>(Target) - static_cast<int64_t>(Call + 5));
    for (unsigned I = 0; I < 4; ++I)
      Code[Call + 1 + I] = static_cast<char>(Displacement >> (8 * I));
  };
  patchCall(CallVariadic, Variadic);
  patchCall(CallHeld, Held);
  patchCall(CallNothing, Nothing);
  patchCall(CallWalk, Walk);
  patchCall(HeldCallsWalk, Walk);
  const auto Input = write("variadic.exe", makePE64(Code));
  const std::string Caller = "sub_" + llvm::utohexstr(Text);
  // Decompiled alone, the caller reads its callees' signatures from their
  // bodies without defining them, and still passes all five to each.
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  for (int Llvm : {0, 1}) {
    SCOPED_TRACE(Llvm ? "LLVM C alone" : "HighC alone");
    const std::string Alone =
        takeString(Llvm ? neverd_decompile_llvm(Session, Text)
                        : neverd_decompile(Session, Text));
    ASSERT_FALSE(Alone.empty()) << takeString(neverd_last_error(Session));
    const std::regex FiveValues(
        R"(\(arg0, (\(\w+\))?1, (\(\w+\))?2, (\(\w+\))?3, (\(\w+\))?4, )"
        R"((\(\w+\))?5\))");
    EXPECT_EQ(std::distance(
                  std::sregex_iterator(Alone.begin(), Alone.end(), FiveValues),
                  std::sregex_iterator()),
              2)
        << Alone;
  }
  for (int Llvm : {0, 1}) {
    SCOPED_TRACE(Llvm ? "LLVM C" : "HighC");
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
        << takeString(neverd_last_error(Session));
    const std::string Unit = takeString(neverd_decompile_all(
        Session, Input.c_str(), /*UseLlvmRoute=*/Llvm, 0, 0));
    ASSERT_FALSE(Unit.empty()) << takeString(neverd_last_error(Session));
    // Each variadic function takes the registers it homes: no read of one is
    // an unknown register, and each call passes all five variadic values.
    EXPECT_EQ(Unit.find("__builtin_trap"), std::string::npos) << Unit;
    const size_t FirstCall = Unit.find("(arg0, 1, 2, 3, 4, 5)");
    ASSERT_NE(FirstCall, std::string::npos) << Unit;
    EXPECT_NE(Unit.find("(arg0, 1, 2, 3, 4, 5)", FirstCall + 1),
              std::string::npos)
        << Unit;
    const std::string Program = write("variadic-" + std::to_string(Llvm) + ".c",
                                      Unit + "\nint main(void) { return " +
                                          Caller + "(100) != 210; }\n");
    for (llvm::StringRef Level : {"-O0", "-O2"}) {
      SCOPED_TRACE(Level.str());
      std::string Binary =
          (Directory / ("variadic-" + std::to_string(Llvm) + Level.str()))
              .string();
#ifdef _WIN32
      Binary += ".exe";
#endif
      std::string Message;
      ASSERT_EQ(llvm::sys::ExecuteAndWait(NEVERD_RUNTIME_FIXTURE_COMPILER,
                                          {NEVERD_RUNTIME_FIXTURE_COMPILER,
                                           Level, "-fno-strict-aliasing", "-w",
                                           Program, "-o", Binary},
                                          std::nullopt, {}, 60, 0, &Message),
                0)
          << Message << Unit;
      EXPECT_EQ(llvm::sys::ExecuteAndWait(Binary, {Binary}, std::nullopt, {},
                                          60, 0, &Message),
                0)
          << Message << Unit;
    }
  }
}

TEST(SessionNames, DemanglesAsIdentitiesDo) {
  EXPECT_EQ(takeString(neverd_demangle("_ZN8QDomNodeC1Ev")),
            "QDomNode::QDomNode()");
  // An ELF PLT entry or a Mach-O symbol carries one underscore more.
  EXPECT_EQ(takeString(neverd_demangle("__ZNK14QMessageLogger7warningEPKcz")),
            "QMessageLogger::warning(char const*, ...) const");
  EXPECT_EQ(takeString(neverd_demangle("?f@@YAXXZ")), "void __cdecl f(void)");
  // Rust reads without the legacy hash, Swift as a declaration path.
  EXPECT_EQ(
      takeString(neverd_demangle("_ZN4core3fmt5write17h0123456789abcdefE")),
      "core::fmt::write");
  EXPECT_EQ(takeString(neverd_demangle("_$s4Demo3BoxC5countSivg")),
            "Demo.Box.count.getter");
  EXPECT_EQ(takeString(neverd_demangle("main")), "main");
  EXPECT_EQ(neverd_demangle(nullptr), nullptr);
}

TEST(SessionTextDecoding, DecodesBytesForDisplayInAnyEncoding) {
  const unsigned char GBK[] = {'a', 0xd6, 0xd0, 0xff, 0x80};
  EXPECT_EQ(takeString(neverd_decode_text_json(GBK, sizeof(GBK), "gbk")),
            "{\"cells\":[\"a\",\"\xe4\xb8\xad\",\"\",null,\"\xe2\x82\xac\"]}");
  const unsigned char Wide[] = {'O', 0, 'K', 0, 0x0a, 0};
  EXPECT_EQ(takeString(neverd_decode_text_json(Wide, sizeof(Wide), "utf-16le")),
            R"({"cells":["O","","K","",null,null]})");
  EXPECT_EQ(neverd_decode_text_json(GBK, sizeof(GBK), "ebcdic"), nullptr);
  EXPECT_EQ(neverd_decode_text_json(GBK, -1, "gbk"), nullptr);
}

TEST_F(SessionCAPITest, DecompileDiffPreservesEqualSuccessfulOutputs) {
  expectDecompileDiff("6001600055", true);
}

TEST_F(SessionCAPITest, DecompileDiffPreservesDistinctSuccessfulOutputs) {
  expectDecompileDiff("6002600055", false);
}

TEST_F(SessionCAPITest, QueryJSONPreservesASCIIFileSpelling) {
  const auto Input = write("query sample.elf", makeNamedNativeELF("entry"));
  expectQueryJSONFileSpelling(Input);
}

#ifndef _WIN32
TEST_F(SessionCAPITest, QueryJSONPreservesUTF8FileSpelling) {
  // Valid UTF-8 bytes exercise the POSIX path spelling contract.
  const auto Input = write("r\xc3\xa9sum\xc3\xa9-\xe5\x85\xa5\xe5\x8f\xa3.elf",
                           makeNamedNativeELF("entry"));
  expectQueryJSONFileSpelling(Input);
}
#endif

TEST_F(SessionCAPITest, DashboardHashesTheInputFile) {
  const auto Input = write("hashed.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  auto Dashboard =
      llvm::json::parse(takeString(neverd_dashboard_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Dashboard))
      << llvm::toString(Dashboard.takeError());
  const auto *Hashes = Dashboard->getAsObject()->getObject("hashes");
  ASSERT_NE(Hashes, nullptr);
  // zlib's CRC-32 and MD5 of the ten input bytes.
  EXPECT_EQ(Hashes->getString("crc32"), "704fe0d2");
  EXPECT_EQ(Hashes->getString("md5"), "9ee02fc015f79641c0620e674c5be3c7");
}

TEST_F(SessionCAPITest, ExportsEmptyBeforeAndAfterLoad) {
  EXPECT_EQ(takeString(neverd_exports_json(Session)), "[]");
  const auto Input = write("no-exports.evm", "00");
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  EXPECT_EQ(takeString(neverd_exports_json(Session)), "[]");
}

TEST_F(SessionCAPITest, ExportsPreserveRowsAndText) {
  const auto Input = write("exports.elf", makeNamedNativeELF("entry"));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto &Exports = neverd::sdk::toSession(Session)->Img.Exports;
  Exports = {{"", 0, 0},
             {"quote\"\\\n\t\b\f\r\x01", 17, 0x123},
             {"valid_\xc3\xa9_\xe4\xb8\xad_\xf0\x9f\x98\x80", 0xffffffffU,
              0xffffffffffffffffULL},
             {std::string("nul\0tail", 8), 7, 0x100000000ULL},
             {"bad_\xff\x80", 2, 0x90},
             {"duplicate", 4, 0x10},
             {"duplicate", 4, 0x10}};
  EXPECT_EQ(
      takeString(neverd_exports_json(Session)),
      R"([{"addr":"0x0","name":"","ordinal":0},)"
      R"({"addr":"0x123","name":"quote\"\\\n\t\u0008\u000c\r\u0001","ordinal":17},)"
      R"({"addr":"0xFFFFFFFFFFFFFFFF","name":"valid_)"
      "\xc3\xa9_\xe4\xb8\xad_\xf0\x9f\x98\x80"
      R"(","ordinal":4294967295},)"
      R"({"addr":"0x100000000","name":"nul\u0000tail","ordinal":7},)"
      R"({"addr":"0x90","name":"bad_)"
      "\xef\xbf\xbd\xef\xbf\xbd"
      R"(","ordinal":2},)"
      R"({"addr":"0x10","name":"duplicate","ordinal":4},)"
      R"({"addr":"0x10","name":"duplicate","ordinal":4}])");
}

TEST_F(SessionCAPITest, ExportsReadCurrentImageRows) {
  const auto Input = write("export-edits.elf", makeNamedNativeELF("entry"));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto &Exports = neverd::sdk::toSession(Session)->Img.Exports;
  Exports = {{"before", 1, 0x1000}};
  EXPECT_EQ(takeString(neverd_exports_json(Session)),
            R"([{"addr":"0x1000","name":"before","ordinal":1}])");
  Exports.front() = {"after", 9, 0x2000};
  Exports.push_back({"added", 10, 0x3000});
  EXPECT_EQ(takeString(neverd_exports_json(Session)),
            R"([{"addr":"0x2000","name":"after","ordinal":9},)"
            R"({"addr":"0x3000","name":"added","ordinal":10}])");
  Exports.clear();
  EXPECT_EQ(takeString(neverd_exports_json(Session)), "[]");
}

TEST_F(SessionCAPITest, EntryPointsIncludeEVMZeroAddress) {
  const std::string Input = write("entry.evm", "00");
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto Parsed = llvm::json::parse(takeString(neverd_entrypoints_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Parsed)) << llvm::toString(Parsed.takeError());
  const auto *Entries = Parsed->getAsArray();
  ASSERT_NE(Entries, nullptr);
  ASSERT_EQ(Entries->size(), 1u);
  const auto *Entry = (*Entries)[0].getAsObject();
  ASSERT_NE(Entry, nullptr);
  EXPECT_EQ(Entry->getString("type"), "entry");
  EXPECT_EQ(Entry->getString("addr"), "0x0");
  EXPECT_EQ(Entry->getString("name"), "evm_entry");

  auto Dashboard =
      llvm::json::parse(takeString(neverd_dashboard_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Dashboard))
      << llvm::toString(Dashboard.takeError());
  const auto *Object = Dashboard->getAsObject();
  ASSERT_NE(Object, nullptr);
  const auto *Counts = Object->getObject("counts");
  ASSERT_NE(Counts, nullptr);
  EXPECT_EQ(Counts->getInteger("entrypoints"), 1);
  EXPECT_EQ(Counts->getInteger("entrypoints"),
            static_cast<int64_t>(Entries->size()));
}

TEST_F(SessionCAPITest, EntryPointsPreserveNativeAddress) {
  const std::string Input = write("entry.elf", makeNamedNativeELF("entry"));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto Parsed = llvm::json::parse(takeString(neverd_entrypoints_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Parsed)) << llvm::toString(Parsed.takeError());
  const auto *Entries = Parsed->getAsArray();
  ASSERT_NE(Entries, nullptr);
  ASSERT_EQ(Entries->size(), 1u);
  const auto *Entry = (*Entries)[0].getAsObject();
  ASSERT_NE(Entry, nullptr);
  EXPECT_EQ(Entry->getString("type"), "entry");
  EXPECT_EQ(Entry->getString("addr"), "0x400078");
  EXPECT_EQ(Entry->getString("name"), "entry");

  auto Dashboard =
      llvm::json::parse(takeString(neverd_dashboard_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Dashboard))
      << llvm::toString(Dashboard.takeError());
  const auto *Object = Dashboard->getAsObject();
  ASSERT_NE(Object, nullptr);
  const auto *Counts = Object->getObject("counts");
  ASSERT_NE(Counts, nullptr);
  EXPECT_EQ(Counts->getInteger("entrypoints"), 1);
  EXPECT_EQ(Counts->getInteger("entrypoints"),
            static_cast<int64_t>(Entries->size()));
}

TEST_F(SessionCAPITest, EntryPointsOmitAbsentNativeAddress) {
  std::string Bytes = makeNativeELF(false);
  llvm::object::ELF64LE::Ehdr Header{};
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  Header.e_entry = 0;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  const std::string Input = write("no-entry.elf", Bytes);
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto Parsed = llvm::json::parse(takeString(neverd_entrypoints_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Parsed)) << llvm::toString(Parsed.takeError());
  const auto *Entries = Parsed->getAsArray();
  ASSERT_NE(Entries, nullptr);
  EXPECT_TRUE(Entries->empty());

  auto Dashboard =
      llvm::json::parse(takeString(neverd_dashboard_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Dashboard))
      << llvm::toString(Dashboard.takeError());
  const auto *Object = Dashboard->getAsObject();
  ASSERT_NE(Object, nullptr);
  const auto *Counts = Object->getObject("counts");
  ASSERT_NE(Counts, nullptr);
  EXPECT_EQ(Counts->getInteger("entrypoints"), 0);
  EXPECT_EQ(Counts->getInteger("entrypoints"),
            static_cast<int64_t>(Entries->size()));
}

TEST_F(SessionCAPITest, EntryPointsPreserveKindsOrderDuplicatesAndNames) {
  const auto Input = write("runtime-entries.elf", makeNamedNativeELF("entry"));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto &Img = neverd::sdk::toSession(Session)->Img;
  const auto Entry = Img.Entry;
  ASSERT_EQ(Entry, 0x400078u);
  Img.DynInfo.InitAddr = Entry + 0x10;
  Img.DynInfo.FiniAddr = Entry + 0x30;
  Img.DynInfo.PreinitArray = {Entry + 0x20, 0, Entry + 0x30};
  Img.DynInfo.InitArray = {0, Entry + 0x10, Entry + 0x10};
  Img.DynInfo.FiniArray = {Entry + 0x40, Entry + 0x20};
  const auto AddSymbol = [&](const char *Name, neverd::va_t Addr, bool IsFunc,
                             bool IsSection = false) {
    neverd::Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Addr;
    Sym.IsFunc = IsFunc;
    Sym.IsSection = IsSection;
    Img.Symbols.push_back(std::move(Sym));
  };
  const auto AddExport = [&](const char *Name, neverd::va_t Addr) {
    neverd::Export Exp;
    Exp.Name = Name;
    Exp.Addr = Addr;
    Img.Exports.push_back(std::move(Exp));
  };
  AddExport("init_export", Entry + 0x10);
  AddSymbol("init_symbol", Entry + 0x10, true);
  AddExport("", Entry + 0x20);
  AddExport("later_export", Entry + 0x20);
  AddSymbol("label", Entry + 0x20, false);
  AddSymbol("initializer", Entry + 0x20, true);
  AddSymbol(".text", Entry + 0x30, false, /*IsSection=*/true);
  AddSymbol("first_label", Entry + 0x30, false);
  AddSymbol("second_label", Entry + 0x30, false);

  auto Parsed = llvm::json::parse(takeString(neverd_entrypoints_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Parsed)) << llvm::toString(Parsed.takeError());
  auto Expected = llvm::json::parse(R"([
    {"type":"entry","addr":"0x400078","name":"entry"},
    {"type":"init","addr":"0x400088","name":"init_export"},
    {"type":"fini","addr":"0x4000A8","name":"first_label"},
    {"type":"preinit_array","addr":"0x400098","name":"initializer"},
    {"type":"preinit_array","addr":"0x4000A8","name":"first_label"},
    {"type":"init_array","addr":"0x400088","name":"init_export"},
    {"type":"init_array","addr":"0x400088","name":"init_export"},
    {"type":"fini_array","addr":"0x4000B8","name":"sub_4000B8"},
    {"type":"fini_array","addr":"0x400098","name":"initializer"}
  ])");
  ASSERT_TRUE(static_cast<bool>(Expected))
      << llvm::toString(Expected.takeError());
  EXPECT_EQ(*Parsed, *Expected);
}

TEST_F(SessionCAPITest, EntryPointsReadCurrentImageNames) {
  const auto Input = write("entry-names.elf", makeNamedNativeELF("entry"));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto &Img = neverd::sdk::toSession(Session)->Img;
  Img.DynInfo.InitArray = {Img.Entry, Img.Entry};
  // Start with symbol names; a new export below must take precedence.
  Img.Exports.clear();
  const auto CheckNames = [&](llvm::StringRef Expected) {
    auto Parsed =
        llvm::json::parse(takeString(neverd_entrypoints_json(Session)));
    ASSERT_TRUE(static_cast<bool>(Parsed))
        << llvm::toString(Parsed.takeError());
    const auto *Entries = Parsed->getAsArray();
    ASSERT_NE(Entries, nullptr);
    ASSERT_EQ(Entries->size(), 3u);
    for (const auto &Entry : *Entries) {
      const auto *Row = Entry.getAsObject();
      ASSERT_NE(Row, nullptr);
      EXPECT_EQ(Row->getString("name"), Expected);
    }
  };
  CheckNames("entry");
  for (auto &Sym : Img.Symbols)
    if (Sym.Addr == Img.Entry && Sym.Name == "entry")
      Sym.Name = "renamed_entry";
  CheckNames("renamed_entry");
  neverd::Export Exp;
  Exp.Addr = Img.Entry;
  Exp.Name = "exported_entry";
  Img.Exports.push_back(std::move(Exp));
  CheckNames("exported_entry");
}

TEST_F(SessionCAPITest, SidecarWritesRespectWorkerOwnership) {
  const std::string Input = write("owned.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_EQ(takeString(neverd_func_name(Session, 0)), "evm_entry");
  neverd_annotation_set(Session, 0, "staged note");
  {
    neverd::ProjectWriteLock Writer(Input);
    ASSERT_TRUE(static_cast<bool>(Writer)) << Writer.error();
    EXPECT_NE(neverd_annotations_save(Session), 0);
    EXPECT_FALSE(std::filesystem::exists(Input + ".neverd/annotations.json"));
    EXPECT_NE(neverd_rename_func(Session, "evm_entry", "blocked_name"), 0);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "evm_entry");
    EXPECT_EQ(takeString(neverd_renames_json(Session)), "[]");
    EXPECT_FALSE(std::filesystem::exists(Input + ".neverd/renames.json"));
    // Read-only views remain usable while another writer owns the input.
    EXPECT_EQ(takeString(neverd_annotation_get(Session, 0)), "staged note");
  }
  ASSERT_EQ(neverd_annotations_save(Session), 0);
  ASSERT_EQ(neverd_rename_func(Session, "evm_entry", "saved_name"), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "saved_name");
  EXPECT_TRUE(std::filesystem::exists(Input + ".neverd/annotations.json"));
  EXPECT_TRUE(std::filesystem::exists(Input + ".neverd/renames.json"));
}

TEST_F(SessionCAPITest, RenamedFunctionIsFoundByItsOriginalName) {
  const std::string Input = write("renamed-lookup.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(takeString(neverd_func_name(Session, 0)), "evm_entry");
  ASSERT_EQ(neverd_rename_func(Session, "evm_entry", "saved_name"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "saved_name"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  // Reopening reads the rename sidecar and still finds the original name.
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "saved_name");
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "no_such_function"), -1);
}

TEST_F(SessionCAPITest, OperandFormatsPersistByInstructionAndOperand) {
  const auto Input = write("operands.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Entry = neverd_session_entry_addr(Session);
  const std::string EntryHex = "0x" + llvm::utohexstr(Entry);
  ASSERT_EQ(
      neverd_operand_format_set(Session, Entry, 1, R"({"base":"decimal"})"), 0)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_operand_format_set(Session, Entry, 0,
                                      R"({"base":"hex","negate":true})"),
            0);
  const std::string Rows =
      "[{\"addr\":\"" + EntryHex +
      "\",\"operands\":[{\"base\":\"hex\",\"invert\":false,\"negate\":true,"
      "\"operand\":0},{\"base\":\"decimal\",\"invert\":false,\"negate\":"
      "false,\"operand\":1}]}]";
  EXPECT_EQ(takeString(neverd_operand_formats_json(Session)), Rows);
  // A base the table does not name, an operand past the eighth and a flag
  // that is no boolean are refused.
  EXPECT_EQ(neverd_operand_format_set(Session, Entry, 1, R"({"base":"octal"})"),
            -1);
  EXPECT_EQ(neverd_operand_format_set(Session, Entry, 8, R"({"base":"hex"})"),
            -1);
  EXPECT_EQ(neverd_operand_format_set(Session, Entry, 1,
                                      R"({"base":"hex","negate":1})"),
            -1);
  EXPECT_EQ(takeString(neverd_operand_formats_json(Session)), Rows);
  // Saved, the formats come back with the input.
  ASSERT_EQ(neverd_operand_formats_save(Session), 0)
      << takeString(neverd_last_error(Session));
  {
    neverd_session_t Reopened = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Reopened, Input.c_str()), 1);
    EXPECT_EQ(takeString(neverd_operand_formats_json(Reopened)), Rows);
    neverd_session_destroy(Reopened);
  }
  // The listing's own spelling, or none, forgets an operand's format.
  ASSERT_EQ(
      neverd_operand_format_set(Session, Entry, 0, R"({"base":"number"})"), 0);
  ASSERT_EQ(neverd_operand_format_set(Session, Entry, 1, nullptr), 0);
  EXPECT_EQ(takeString(neverd_operand_formats_json(Session)), "[]");
  // Formats belong to code; data takes none.
  const auto Data = write("operands-data.elf",
                          makeDataELF(std::string_view("\x01\x02\x03\x04", 4)));
  neverd_session_t DataSession = neverd_session_create();
  ASSERT_EQ(neverd_session_load(DataSession, Data.c_str()), 1);
  EXPECT_EQ(neverd_operand_format_set(DataSession, DataELFData, 0,
                                      R"({"base":"hex"})"),
            -1);
  EXPECT_NE(takeString(neverd_last_error(DataSession)).find("executable"),
            std::string::npos);
  EXPECT_EQ(neverd_operand_format_set(DataSession, DataELFEntry, 0,
                                      R"({"base":"hex"})"),
            0);
  neverd_session_destroy(DataSession);
}

TEST_F(SessionCAPITest, OperandEnumsNameAArch64Immediates) {
  // mov w0, #7: the operand clients count second spells the immediate.
  const auto Input = write("operands-arm64.elf", makeNativeELF(true));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Entry = neverd_session_entry_addr(Session);
  auto Declared = llvm::json::parse(takeString(neverd_local_types_declare(
      Session, "enum SEVENS { SEVEN = 7 };", nullptr)));
  ASSERT_TRUE(static_cast<bool>(Declared))
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(Declared->getAsObject()->getArray("problems")->size(), 0u);
  // A register is no immediate.
  EXPECT_EQ(neverd_operand_format_set(Session, Entry, 0,
                                      R"({"base":"enum","type":"SEVENS"})"),
            -1);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("immediate"),
            std::string::npos);
  ASSERT_EQ(neverd_operand_format_set(Session, Entry, 1,
                                      R"({"base":"enum","type":"SEVENS"})"),
            0)
      << takeString(neverd_last_error(Session));
  // The display names it with the immediate's `#`; the decoder's text stays.
  const auto Rows = takeString(neverd_disasm_json(Session, Entry, 1));
  EXPECT_NE(Rows.find(R"("display_op_str":"w0, #SEVEN")"), std::string::npos)
      << Rows;
  EXPECT_NE(Rows.find(R"("op_str":"w0, #7")"), std::string::npos) << Rows;
}

TEST_F(SessionCAPITest, OperandEnumsNameWholeARMVectorImmediates) {
  // vmov.i64 d0, #0xff00ff00ff00ff00; bx lr: a 64-bit element's immediate is
  // all of its bits, never its low half.
  const auto Path =
      write("vector.bin", std::string("\x3a\x0e\x82\xf3\x1e\xff\x2f\xe1", 8));
  ASSERT_EQ(
      neverd_session_set_load_options(
          Session, R"({"loader":"binary","processor":"arm","base":"0x10000"})"),
      0)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  auto Declared = llvm::json::parse(takeString(neverd_local_types_declare(
      Session,
      "enum NARROW { LOW = 0xff00ff00 };"
      "enum WIDE : unsigned long long { PATTERN = 0xff00ff00ff00ff00ULL };",
      nullptr)));
  ASSERT_TRUE(static_cast<bool>(Declared))
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(Declared->getAsObject()->getArray("problems")->size(), 0u);
  // The low half's enumerator names nothing: the number stays whole.
  ASSERT_EQ(neverd_operand_format_set(Session, 0x10000, 1,
                                      R"({"base":"enum","type":"NARROW"})"),
            0)
      << takeString(neverd_last_error(Session));
  auto Rows = takeString(neverd_disasm_json(Session, 0x10000, 1));
  EXPECT_EQ(Rows.find("LOW"), std::string::npos) << Rows;
  EXPECT_NE(Rows.find(R"("display_op_str":"d0, #0xFF00FF00FF00FF00")"),
            std::string::npos)
      << Rows;
  ASSERT_EQ(neverd_operand_format_set(Session, 0x10000, 1,
                                      R"({"base":"enum","type":"WIDE"})"),
            0)
      << takeString(neverd_last_error(Session));
  Rows = takeString(neverd_disasm_json(Session, 0x10000, 1));
  EXPECT_NE(Rows.find(R"("display_op_str":"d0, #PATTERN")"), std::string::npos)
      << Rows;
}

TEST_F(SessionCAPITest, UserNamesNameDataInSymbolsAndC) {
  // lea rax, [rip + d] to the data, then ret: the code takes the address of
  // data no symbol names.
  std::string Code = "\x48\x8d\x05";
  const auto Displacement =
      static_cast<uint32_t>(DataELFData - (DataELFEntry + 7));
  for (unsigned I = 0; I < 4; ++I)
    Code += static_cast<char>(Displacement >> (8 * I));
  Code += '\xc3';
  const auto Input =
      write("user-names.elf",
            makeDataELF(std::string_view("\x01\x02\x03\x04", 4), Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const std::string Row = "{\"addr\":\"0x" + llvm::utohexstr(DataELFData) +
                          "\",\"name\":\"table_base\",\"size\":0}";
  ASSERT_EQ(neverd_rename_addr(Session, DataELFData, "table_base"), 0)
      << takeString(neverd_last_error(Session));
  // The symbols name it, and so does the C.
  EXPECT_NE(takeString(neverd_data_symbols_json(Session)).find(Row),
            std::string::npos);
  ASSERT_GE(neverd_session_discover_functions(Session), 1);
  EXPECT_NE(
      takeString(neverd_decompile(Session, DataELFEntry)).find("table_base"),
      std::string::npos);
  // The name is saved with the input and comes back with it.
  {
    neverd_session_t Reopened = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Reopened, Input.c_str()), 1);
    EXPECT_NE(takeString(neverd_data_symbols_json(Reopened)).find(Row),
              std::string::npos);
    neverd_session_destroy(Reopened);
  }
  // A name has no spaces, and names an address in the image.
  EXPECT_EQ(neverd_rename_addr(Session, DataELFData, "table base"), -1);
  EXPECT_EQ(neverd_rename_addr(Session, 0x10, "nowhere"), -1);
  // Taking the name away leaves the data unnamed again.
  ASSERT_EQ(neverd_rename_addr(Session, DataELFData, nullptr), 0);
  EXPECT_EQ(takeString(neverd_data_symbols_json(Session)).find("table_base"),
            std::string::npos);
  EXPECT_EQ(
      takeString(neverd_decompile(Session, DataELFEntry)).find("table_base"),
      std::string::npos);
}

TEST_F(SessionCAPITest, ReturnedImageAddressKeepsStorageAcrossAccessWidths) {
  // The entry calls a reader for each access width, then returns the address
  // of the data they read, which no symbol names. Its escaping pointer must
  // retain the whole object, whether other functions agree on one width,
  // disagree or never access it. A width-derived scalar is not its extent.
  const auto Bytes32 = [](uint64_t Value) {
    std::string Bytes;
    for (unsigned I = 0; I < 4; ++I)
      Bytes += static_cast<char>(static_cast<uint32_t>(Value) >> (8 * I));
    return Bytes;
  };
  const auto Program = [&](const std::vector<unsigned> &Widths) {
    std::string Entry, Readers;
    uint64_t Reader = DataELFEntry + 5 * Widths.size() + 8;
    for (const unsigned Width : Widths) {
      // call reader
      Entry += "\xe8" + Bytes32(Reader - (DataELFEntry + Entry.size() + 5));
      // mov rax, [rip + data] or mov eax, [rip + data]; ret
      const std::string Load = Width == 8 ? std::string("\x48\x8b\x05", 3)
                                          : std::string("\x8b\x05", 2);
      const uint64_t Next = Reader + Load.size() + 4;
      Readers += Load + Bytes32(DataELFData - Next) + "\xc3";
      Reader = Next + 1;
    }
    // lea rax, [rip + data]; ret
    Entry += std::string("\x48\x8d\x05", 3) +
             Bytes32(DataELFData - (DataELFEntry + Entry.size() + 7)) + "\xc3";
    return Entry + Readers;
  };
  const std::string Data = llvm::utohexstr(DataELFData);
  const std::vector<unsigned> Cases[] = {{8}, {8, 4}, {}};
  for (const auto &Widths : Cases) {
    SCOPED_TRACE(Widths.size());
    const auto Input =
        write("listing-names-" + std::to_string(Widths.size()) + ".elf",
              makeDataELF(std::string(8, '\x11'), Program(Widths)));
    neverd_session_t Names = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Names, Input.c_str()), 1)
        << takeString(neverd_last_error(Names));
    ASSERT_GE(neverd_session_discover_functions(Names),
              static_cast<int>(Widths.size()) + 1);
    const std::string HighC = takeString(neverd_decompile(Names, DataELFEntry));
    EXPECT_NE(HighC.find("unsigned char g_" + Data + "_bytes[8] = "),
              std::string::npos)
        << HighC;
    EXPECT_NE(HighC.find("&g_" + Data + "_bytes[0]"), std::string::npos)
        << HighC;
    const std::string LLVMC =
        takeString(neverd_decompile_llvm(Names, DataELFEntry));
    // LLVMC's loaded-image view keeps one external storage identity. Naming
    // this interior address as a separate object would lose that relation.
    EXPECT_NE(LLVMC.find("/* neverd.image: 0x400000 "), std::string::npos)
        << LLVMC << takeString(neverd_last_error(Names));
    EXPECT_NE(LLVMC.find("extern uint8_t unk_400000[4104];"), std::string::npos)
        << LLVMC << takeString(neverd_last_error(Names));
    neverd_session_destroy(Names);
  }
}

TEST_F(SessionCAPITest, ReturnedDataAddressKeepsOriginalImageStorage) {
  if (std::string_view(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "native C fixture compiler unavailable";
  std::string Code = "\x48\x8d\x05";
  const auto Displacement =
      static_cast<uint32_t>(DataELFData - (DataELFEntry + 7));
  for (unsigned I = 0; I < 4; ++I)
    Code += static_cast<char>(Displacement >> (8 * I));
  Code += '\xc3';
  const auto Input =
      write("returned-storage.elf", makeDataELF(std::string(8, '\x11'), Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_GE(neverd_session_discover_functions(Session), 1);
  constexpr std::string_view Harness = R"(
#include <stdint.h>
uint8_t unk_400000[4104];
uint64_t sub_4000B0(void);
int main(void) {
  uint8_t *returned = (uint8_t *)(uintptr_t)sub_4000B0();
  if (returned != unk_400000 + 4096) return 1;
  unk_400000[4096] = 0xa7;
  if (returned[0] != 0xa7) return 2;
  returned[1] = 0x5c;
  if (unk_400000[4097] != 0x5c) return 3;
  return 0;
}
)";
  for (int NoOpt : {0, 1}) {
    SCOPED_TRACE(NoOpt);
    const auto Source =
        takeString(neverd_decompile_llvm_ex(Session, DataELFEntry, NoOpt));
    ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
    const auto Binary = buildProgramFrom(
        "returned-storage-" + std::to_string(NoOpt), {Source, Harness});
    ASSERT_FALSE(Binary.empty());
    std::string Message;
    EXPECT_EQ(llvm::sys::ExecuteAndWait(Binary, {Binary}, std::nullopt, {}, 60,
                                        0, &Message),
              0)
        << Message << Source;
  }
}

std::string accessWidthCacheELF(unsigned FirstWidth = 8,
                                unsigned SecondWidth = 8) {
  std::string Code(0x30, '\xcc');
  for (const auto [Offset, Width] :
       {std::pair{0u, FirstWidth}, std::pair{0x20u, SecondWidth}}) {
    std::string Load = Width == 8 ? std::string("\x48\x8b\x05", 3)
                                  : std::string("\x8b\x05", 2);
    const auto Delta = static_cast<uint32_t>(
        DataELFData - (DataELFEntry + Offset + Load.size() + 4));
    for (unsigned I = 0; I < 4; ++I)
      Load += static_cast<char>(Delta >> (8 * I));
    Load += '\xc3';
    Code.replace(Offset, Load.size(), Load);
  }
  // The source consumes the width of a real image object, rather than
  // folding a read-only load to an integer constant before naming it.
  return makeDataELF(std::string(8, '\x11'), Code, /*Writable=*/true);
}

void seedAccessWidthFunctions(neverd_session_t Session) {
  auto &State = *neverd::sdk::toSession(Session);
  State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, 8),
                       neverd::Symbol::makeFunc(DataELFEntry + 0x20, 8)};
  neverd::sdk::SessionTestAccess::resetFunctions(State);
}

/// An ELF image of \p Architecture whose entry runs \p Code, with code to
/// 0x200 bytes past the entry and __libc_start_main's slot at \p Slot, in a
/// data segment that holds \p Data.
neverd::BinaryImage startupImage(neverd::Arch Architecture, neverd::va_t Entry,
                                 std::vector<uint8_t> Code, neverd::va_t Slot,
                                 std::vector<uint8_t> Data = {}) {
  neverd::BinaryImage Img;
  Img.Arch = Architecture;
  Img.Bits = Architecture == neverd::Arch::X86 ? neverd::Bitness::Bits32
                                               : neverd::Bitness::Bits64;
  Img.Format = neverd::BinaryFormat::ELF;
  Img.Base = Img.Entry = Entry;
  Code.resize(0x200, 0);
  neverd::Segment Text;
  Text.Name = ".text";
  Text.VA = Entry;
  Text.Size = Code.size();
  Text.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Text.Data = std::move(Code);
  Img.Segments.push_back(std::move(Text));
  Data.resize(0x10, 0);
  neverd::Segment Slots;
  Slots.Name = ".got";
  Slots.VA = Slot;
  Slots.Size = Data.size();
  Slots.Flags = neverd::SegmentFlags::Readable | neverd::SegmentFlags::Writable;
  Slots.Data = std::move(Data);
  Img.Segments.push_back(std::move(Slots));
  Img.Imports.push_back({"libc.so.6", "__libc_start_main", 0, Slot});
  return Img;
}

TEST(ProgramMain, IsWhatTheEntryPassesTheStartRoutine) {
  using neverd::sdk::SessionTestAccess;
  // x86-64: lea rdi, [rip + main]; call [rip + __libc_start_main slot].
  EXPECT_EQ(SessionTestAccess::programMain(
                startupImage(neverd::Arch::X64, 0x401000,
                             {0x48, 0x8d, 0x3d, 0xf9, 0x00, 0x00, 0x00, 0xff,
                              0x15, 0xf3, 0x0f, 0x00, 0x00, 0xf4},
                             0x402000)),
            0x401100u);
  // x86-64 PIC: mov rdi, [rip + main's GOT slot], which holds main.
  EXPECT_EQ(SessionTestAccess::programMain(startupImage(
                neverd::Arch::X64, 0x401000,
                {0x48, 0x8b, 0x3d, 0x01, 0x10, 0x00, 0x00, 0xff, 0x15, 0xf3,
                 0x0f, 0x00, 0x00, 0xf4},
                0x402000, {0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x11, 0x40})),
            0x401100u);
  // i386 passes main in the stack word the call finds on top: push main;
  // call [slot].
  EXPECT_EQ(SessionTestAccess::programMain(
                startupImage(neverd::Arch::X86, 0x8048000,
                             {0x68, 0x00, 0x81, 0x04, 0x08, 0xff, 0x15, 0x00,
                              0x90, 0x04, 0x08, 0xf4},
                             0x8049000)),
            0x8048100u);
  // AArch64: adrp x0, main; add x0, x0, :lo12:main; ldr x16, slot;
  // blr x16.
  EXPECT_EQ(SessionTestAccess::programMain(
                startupImage(neverd::Arch::AArch64, 0x400000,
                             {0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x04, 0x91,
                              0xd0, 0x7f, 0x00, 0x58, 0x00, 0x02, 0x3f, 0xd6},
                             0x401000)),
            0x400100u);
}

TEST(ProgramMain, NeedsTheStartRoutineToBeTheEntrysFirstCall) {
  using neverd::sdk::SessionTestAccess;
  // Another import called first ends the search.
  auto Img = startupImage(neverd::Arch::X64, 0x401000,
                          {0x48, 0x8d, 0x3d, 0xf9, 0x00, 0x00, 0x00, 0xff, 0x15,
                           0xf3, 0x0f, 0x00, 0x00, 0xf4},
                          0x402000);
  Img.Imports.front().Name = "puts";
  EXPECT_FALSE(SessionTestAccess::programMain(Img));
  // Data passed as main is no main.
  EXPECT_FALSE(SessionTestAccess::programMain(
      startupImage(neverd::Arch::X64, 0x401000,
                   {0x48, 0x8d, 0x3d, 0xf9, 0x0f, 0x00, 0x00, 0xff, 0x15, 0xf3,
                    0x0f, 0x00, 0x00, 0xf4},
                   0x402000)));
  // Without the start-up code to read, a symbol of the image names main.
  neverd::Symbol Main = neverd::Symbol::makeFunc(0x401180);
  Main.Name = "main";
  Main.Origin = neverd::NameOrigin::Stated;
  Img.Symbols.push_back(Main);
  EXPECT_EQ(SessionTestAccess::programMain(Img), 0x401180u);
}

TEST_F(SessionCAPITest, FunctionPagesReuseOneCompleteAddressOrder) {
  auto &State = *neverd::sdk::toSession(Session);
  State.Functions = {{50, 8, "last"},
                     {0, 4, "zero"},
                     {30, 8, "middle"},
                     {10, 8, "first"},
                     {30, 8, "alias"}};
  State.functionListChanged();
  using neverd::sdk::SessionTestAccess;
  auto Page = SessionTestAccess::functionPage(State, 0, 2);
  ASSERT_EQ(Page.Functions.size(), 2u);
  EXPECT_EQ(Page.Functions[0]->Entry, 0u);
  EXPECT_EQ(Page.Functions[1]->Entry, 10u);
  ASSERT_EQ(Page.NextEntry, 30u);
  ASSERT_TRUE(State.FunctionPages);
  const auto *Order = State.FunctionPages->Ordered.data();
  Page = SessionTestAccess::functionPage(State, *Page.NextEntry, 2);
  ASSERT_EQ(Page.Functions.size(), 2u);
  EXPECT_EQ(Page.Functions[0]->Entry, 30u);
  EXPECT_EQ(Page.Functions[0]->Name, "middle");
  EXPECT_EQ(Page.Functions[1]->Entry, 50u);
  EXPECT_FALSE(Page.NextEntry);
  EXPECT_EQ(State.FunctionPages->Ordered.data(), Order);
  Page = SessionTestAccess::functionPage(State, 11, 0);
  ASSERT_EQ(Page.Functions.size(), 1u);
  EXPECT_EQ(Page.Functions[0]->Entry, 30u);
  EXPECT_EQ(Page.NextEntry, 50u);
  EXPECT_TRUE(
      SessionTestAccess::functionPage(State, 51, 4096).Functions.empty());
  // Same allocation and count, but a changed entry must rebuild the order.
  State.Functions[0].Entry = 5;
  State.functionListChanged();
  Page = SessionTestAccess::functionPage(State, 0, 4096);
  ASSERT_EQ(Page.Functions.size(), 4u);
  EXPECT_EQ(Page.Functions[1]->Entry, 5u);
  EXPECT_EQ(State.FunctionPages->Revision, State.FunctionListRevision);
  // Vector replacement retires all borrowed pointers, including on reload.
  State.Functions = {{100, 16, "replacement"}};
  State.functionListChanged();
  Page = SessionTestAccess::functionPage(State, 0, 2);
  ASSERT_EQ(Page.Functions.size(), 1u);
  EXPECT_EQ(Page.Functions.front()->Entry, 100u);
  EXPECT_FALSE(Page.NextEntry);
}

TEST_F(SessionCAPITest, DiscoveryStepsPublishTheSynchronousFunctionsAndProofs) {
  const auto Input = write("discovery-step.elf", accessWidthCacheELF());
  std::unique_ptr<void, decltype(&neverd_session_destroy)> Other(
      neverd_session_create(), neverd_session_destroy);
  ASSERT_EQ(neverd_session_load(Other.get(), Input.c_str()), 1);
  seedAccessWidthFunctions(Other.get());
  ASSERT_GE(neverd_session_discover_functions(Other.get()), 0);
  const auto &Expected = *neverd::sdk::toSession(Other.get());
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  seedAccessWidthFunctions(Session);
  ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
  // A poll starts work but never publishes a partial candidate inventory.
  auto &State = *neverd::sdk::toSession(Session);
  EXPECT_FALSE(State.DiscoveredFunctions);
  EXPECT_EQ(takeString(neverd_session_file_path(Session)), Input);
  EXPECT_EQ(neverd_func_count(Session), 2);
  int Status = 0;
  for (int I = 0; !Status && I < 10000; ++I) {
    Status = neverd_session_discover_functions_step(Session);
    if (!Status)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(Status, 1) << takeString(neverd_last_error(Session));
  EXPECT_EQ(State.Functions, Expected.Functions);
  EXPECT_EQ(State.Img.VerifiedFunctionEntries,
            Expected.Img.VerifiedFunctionEntries);
  EXPECT_EQ(State.Img.CodeRefTargets, Expected.Img.CodeRefTargets);
  EXPECT_FALSE(State.FunctionDiscovery);
  // Synchronous callers can also finish an outstanding snapshot job.
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  seedAccessWidthFunctions(Session);
  ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
  EXPECT_GE(neverd_session_discover_functions(Session), 0);
  EXPECT_EQ(State.Functions, Expected.Functions);
  EXPECT_FALSE(State.FunctionDiscovery);
}

TEST_F(SessionCAPITest, DiscoveryStepsDiscardTheImageReplacedDuringAJob) {
  EXPECT_EQ(neverd_session_discover_functions_step(Session), -1);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("no binary"),
            std::string::npos);
  const auto First = write("first.elf", makeNativeELF(false));
  const auto Next = write("next.elf", makeNativeELF(true));
  ASSERT_EQ(neverd_session_load(Session, First.c_str()), 1);
  ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
  ASSERT_EQ(neverd_session_load(Session, Next.c_str()), 1);
  std::unique_ptr<void, decltype(&neverd_session_destroy)> Other(
      neverd_session_create(), neverd_session_destroy);
  ASSERT_EQ(neverd_session_load(Other.get(), Next.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Other.get()), 0);
  int Status = 0;
  for (int I = 0; !Status && I < 10000; ++I) {
    Status = neverd_session_discover_functions_step(Session);
    if (!Status)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(Status, 1) << takeString(neverd_last_error(Session));
  const auto &State = *neverd::sdk::toSession(Session);
  const auto &Expected = *neverd::sdk::toSession(Other.get());
  EXPECT_EQ(State.Functions, Expected.Functions);
  EXPECT_EQ(State.Img.VerifiedFunctionEntries,
            Expected.Img.VerifiedFunctionEntries);
}

TEST_F(SessionCAPITest, DiscoveryStepsReportOnlyTheCurrentSnapshotsFailure) {
  const auto Input = write("snapshot-failure.elf", makeNativeELF(false));
  std::unique_ptr<void, decltype(&neverd_session_destroy)> Other(
      neverd_session_create(), neverd_session_destroy);
  ASSERT_EQ(neverd_session_load(Other.get(), Input.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Other.get()), 0);
  const auto &Expected = *neverd::sdk::toSession(Other.get());
  auto &State = *neverd::sdk::toSession(Session);
  // A finished job of \p Revision's list whose detector threw.
  const auto FailedJob = [&](uint64_t Revision) {
    std::promise<neverd::sdk::Session::FunctionDiscoveryResult> Failure;
    Failure.set_exception(std::make_exception_ptr(
        std::runtime_error("snapshot detector failed")));
    State.FunctionDiscovery.emplace(neverd::sdk::Session::FunctionDiscoveryJob{
        Revision, Failure.get_future()});
  };
  // A snapshot of an earlier list neither fails this image nor stands for
  // its discovery: the poll starts this image's own snapshot.
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  FailedJob(State.FunctionListRevision - 1);
  ASSERT_EQ(neverd_session_discover_functions_step(Session), 0)
      << takeString(neverd_last_error(Session));
  int Status = 0;
  for (int I = 0; !Status && I < 10000; ++I) {
    Status = neverd_session_discover_functions_step(Session);
    if (!Status)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ASSERT_EQ(Status, 1) << takeString(neverd_last_error(Session));
  EXPECT_EQ(State.Functions, Expected.Functions);
  // Synchronous discovery drains such a job and discovers this image.
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  FailedJob(State.FunctionListRevision - 1);
  EXPECT_GE(neverd_session_discover_functions(Session), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(State.Functions, Expected.Functions);
  EXPECT_FALSE(State.FunctionDiscovery);
  // The current list's own snapshot failing is still a failure.
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  FailedJob(State.FunctionListRevision);
  EXPECT_EQ(neverd_session_discover_functions_step(Session), -1);
  EXPECT_NE(takeString(neverd_last_error(Session))
                .find("function discovery failed: snapshot detector failed"),
            std::string::npos);
  EXPECT_FALSE(State.FunctionDiscovery);
  EXPECT_FALSE(State.DiscoveredFunctions);
}

TEST_F(SessionCAPITest, DiscoveryStepsRetireAnEarlierImagesFinishedJob) {
  const auto Native = write("retired-native.elf", makeNativeELF(false));
  const auto Contract = write("retired-contract.evm", "6001600055");
  auto &State = *neverd::sdk::toSession(Session);
  // A job the next load leaves running is not waited for. An image without
  // native discovery still retires it once it has finished.
  ASSERT_EQ(neverd_session_load(Session, Native.c_str()), 1);
  std::promise<neverd::sdk::Session::FunctionDiscoveryResult> Running;
  State.FunctionDiscovery.emplace(neverd::sdk::Session::FunctionDiscoveryJob{
      State.FunctionListRevision, Running.get_future()});
  ASSERT_EQ(neverd_session_load(Session, Contract.c_str()), 1);
  ASSERT_TRUE(State.FunctionDiscovery);
  EXPECT_EQ(neverd_session_discover_functions_step(Session), 1);
  ASSERT_TRUE(State.FunctionDiscovery);
  Running.set_value({});
  EXPECT_EQ(neverd_session_discover_functions_step(Session), 1);
  EXPECT_FALSE(State.FunctionDiscovery);
  // A finished snapshot is retired by the load that replaces its image.
  ASSERT_EQ(neverd_session_load(Session, Native.c_str()), 1);
  ASSERT_EQ(neverd_session_discover_functions_step(Session), 0);
  ASSERT_TRUE(State.FunctionDiscovery);
  ASSERT_EQ(State.FunctionDiscovery->Result.wait_for(std::chrono::seconds(60)),
            std::future_status::ready);
  ASSERT_EQ(neverd_session_load(Session, Contract.c_str()), 1);
  EXPECT_FALSE(State.FunctionDiscovery);
  // So does synchronous discovery of an image without native discovery.
  std::promise<neverd::sdk::Session::FunctionDiscoveryResult> Finished;
  Finished.set_value({});
  State.FunctionDiscovery.emplace(neverd::sdk::Session::FunctionDiscoveryJob{
      State.FunctionListRevision - 1, Finished.get_future()});
  EXPECT_GE(neverd_session_discover_functions(Session), 0);
  EXPECT_FALSE(State.FunctionDiscovery);
}

TEST_F(SessionCAPITest,
       InstructionFlowScratchDoesNotLeakAcrossInstructionsOrReads) {
  // A read, NOP and return followed by a separate write, NOP and return.
  // Reusing lift storage must not make either NOP/return repeat the access,
  // or hide the conflicting widths the two functions state at the same data.
  std::string Code(0x30, '\xcc');
  for (const auto [Offset, Load] :
       {std::pair{0u, true}, std::pair{0x20u, false}}) {
    std::string Bytes =
        Load ? std::string("\x48\x8b\x05", 3) : std::string("\x89\x05", 2);
    const auto Delta = static_cast<uint32_t>(
        DataELFData - (DataELFEntry + Offset + Bytes.size() + 4));
    for (unsigned I = 0; I < 4; ++I)
      Bytes += static_cast<char>(Delta >> (8 * I));
    Bytes += std::string("\x90\xc3", 2);
    Code.replace(Offset, Bytes.size(), Bytes);
  }
  const auto Input = write("scratch-accesses.elf",
                           makeDataELF(std::string("hello world\0", 12), Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, 9),
                       neverd::Symbol::makeFunc(DataELFEntry + 0x20, 8)};
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  std::string Previous;
  for (unsigned Repeat = 0; Repeat < 3; ++Repeat) {
    const auto Text =
        takeString(neverd_code_refs_json(Session, DataELFEntry, 2));
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
    const auto *Rows = Parsed->getAsObject()->getArray("refs");
    ASSERT_TRUE(Rows && Rows->size() == 2) << Text;
    for (unsigned I = 0; I < 2; ++I) {
      const auto *Row = (*Rows)[I].getAsArray();
      ASSERT_TRUE(Row && Row->size() == 4) << Text;
      EXPECT_EQ(std::stoull((*Row)[0].getAsString()->str(), nullptr, 16),
                DataELFEntry + (I ? 0x20 : 0));
      EXPECT_EQ(std::stoull((*Row)[1].getAsString()->str(), nullptr, 16),
                DataELFData);
      EXPECT_EQ((*Row)[2].getAsString().value_or(""), I ? "write" : "read");
      EXPECT_EQ((*Row)[3].getAsInteger().value_or(0), I ? 4 : 8);
    }
    if (Repeat)
      EXPECT_EQ(Text, Previous);
    Previous = Text;
    const auto Strings =
        takeString(neverd_string_refs_json(Session, nullptr, DataELFEntry, 2));
    auto StringPage = llvm::json::parse(Strings);
    ASSERT_TRUE(static_cast<bool>(StringPage)) << Strings;
    const auto *StringRows = StringPage->getAsObject()->getArray("refs");
    ASSERT_TRUE(StringRows && StringRows->size() == 2) << Strings;
    const auto *Widths =
        neverd::sdk::SessionTestAccess::dataAccessWidths(State);
    ASSERT_TRUE(Widths);
    EXPECT_EQ(Widths->at(DataELFData), 0u);
  }
}

TEST_F(SessionCAPITest,
       InstructionFlowStreamingStoresRetainOriginalNativeRows) {
  const std::string Code("\x66\x0f\xe7\x04\x42\x66\x0f\xe7\x4c\x42\x10\xc3",
                         12);
  const auto Input = write("streaming-stores.elf", makeDataELF("data", Code));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  for (unsigned Repeat = 0; Repeat < 3; ++Repeat) {
    const auto Text = takeString(
        neverd_disasm_json_ex(Session, DataELFEntry, 3, NEVERD_DISASM_FLOW));
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
    const auto *Rows = Parsed->getAsArray();
    ASSERT_TRUE(Rows && Rows->size() == 3) << Text;
    for (unsigned I = 0; I < 2; ++I) {
      const auto *Row = (*Rows)[I].getAsObject();
      ASSERT_TRUE(Row) << Text;
      EXPECT_EQ(Row->getString("mnemonic").value_or(""), "movntdq") << Text;
      EXPECT_FALSE(Row->get("flow")) << Text;
    }
    EXPECT_EQ((*Rows)[2].getAsObject()->getString("flow").value_or(""), "ret")
        << Text;
  }
}

TEST(InstructionFlow, RangesSelectTheFirstModeAndStopAtConflictingEvidence) {
  using namespace neverd;
  BinaryImage Img;
  Img.Format = BinaryFormat::ELF;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Entry = 0x1000;
  Segment &Text = Img.Segments.emplace_back();
  Text.VA = Img.Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {0x48, 0x89, 0xc8, 0xc3};
  Text.Size = Text.FileSz = Text.Data.size();

  // After a 32-bit range, 0x48 must decode as REX.W in this 64-bit range.
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X86));
  std::vector<unsigned> Lengths;
  const auto Read = [&] {
    Lengths.clear();
    return sdk::decodeNativeRange(
        Img, Dec, Img.Entry, Text.Size, Text.Size,
        [&](const DecodedInsn &, const uint8_t *, int Size) {
          Lengths.push_back(Size);
          return true;
        });
  };
  ASSERT_TRUE(Read());
  EXPECT_EQ(Lengths, (std::vector<unsigned>{3, 1}));

  // A Thumb NOP followed by identical bytes in a data region.
  Img.Arch = Arch::ARM;
  Img.Bits = Bitness::Bits32;
  Img.Mode = InstructionMode::MixedARMThumb;
  Img.ARMCodeRegions = {{0x1000, 0x1002, ARMCodeRegionKind::Thumb},
                        {0x1002, 0x1004, ARMCodeRegionKind::Data}};
  Text.Data = {0x00, 0xbf, 0x00, 0xbf};
  EXPECT_FALSE(Read());
  EXPECT_EQ(Lengths, (std::vector<unsigned>{2}));
}

TEST(InstructionFlow, ConditionalCallsKeepTheUnexecutedArm) {
  neverd::BinaryImage Image;
  Image.Arch = neverd::Arch::ARM;
  Image.Bits = neverd::Bitness::Bits32;
  Image.Mode = neverd::InstructionMode::ARM;
  Image.Format = neverd::BinaryFormat::ELF;
  neverd::Segment Text;
  Text.VA = 0x1000;
  Text.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Text.Data.resize(0x24);
  Text.Size = Text.FileSz = Text.Data.size();
  Image.Segments.push_back(std::move(Text));
  auto Target = neverd::Symbol::makeFunc(0x1020, 4);
  Target.Name = "abort";
  Image.Symbols.push_back(Target);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image));
  for (bool Conditional : {false, true}) {
    for (bool Patched : {false, true}) {
      SCOPED_TRACE(Conditional);
      SCOPED_TRACE(Patched);
      // bl 0x1020 versus blne 0x1020 at 0x1000. An unexecuted BLNE
      // continues at 0x1004 even when its target cannot return.
      const std::array<uint8_t, 4> Bytes = {
          6, 0, 0, static_cast<uint8_t>(Conditional ? 0x1b : 0xeb)};
      std::copy(Bytes.begin(), Bytes.end(), Image.Segments[0].Data.begin());
      Image.BytePatchRanges =
          Patched ? std::vector<std::pair<neverd::va_t, uint64_t>>{{0x1020, 4}}
                  : std::vector<std::pair<neverd::va_t, uint64_t>>{};
      neverd::DecodedInsn Insn;
      ASSERT_EQ(Decoder.decodeOne(Bytes.data(), Bytes.size(), 0x1000, Insn), 4);
      const auto Flow =
          neverd::sdk::SessionTestAccess::instructionFlow(Image, Decoder, Insn);
      EXPECT_EQ(Flow.Kind, "call");
      EXPECT_EQ(Flow.Target, 0x1020u);
      EXPECT_EQ(Flow.NoReturn, !Conditional && !Patched);
    }
  }
}

TEST_F(SessionCAPITest, DataAccessWidthsKeepAddressAndExtentEvidence) {
  using namespace neverd;
  auto &State = *sdk::toSession(Session);
  auto &Img = State.Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Entry = 0x1000;
  Segment Text;
  Text.VA = Img.Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  // A stack load shares its first three bytes with an absolute load.
  // The two identical RIP loads reach different addresses. The final
  // absolute load extends past the declared end of the function.
  Text.Data = {0x48, 0x8b, 0x04, 0x24, 0x48, 0x8b, 0x04, 0x25, 0,
               0x30, 0,    0,    0x8b, 0x05, 0x40, 0,    0,    0,
               0x8b, 0x05, 0x40, 0,    0,    0,    0x48, 0x8b, 0x04,
               0x24, 0x48, 0x8b, 0x04, 0x25, 0,    0x40, 0,    0};
  Text.Size = Text.FileSz = Text.Data.size();
  Img.Symbols.push_back(Symbol::makeFunc(Img.Entry, Text.Size - 1));
  Img.Segments.push_back(std::move(Text));
  State.Loaded = true;
  sdk::SessionTestAccess::resetFunctions(State);
  const auto *Widths = sdk::SessionTestAccess::dataAccessWidths(State);
  ASSERT_NE(Widths, nullptr);
  EXPECT_EQ(Widths->at(0x3000), 8u);
  EXPECT_EQ(Widths->at(0x1052), 4u);
  EXPECT_EQ(Widths->at(0x1058), 4u);
  EXPECT_FALSE(Widths->at(0x4000));
  const auto Full = sdk::SessionTestAccess::collectDataAccessWidths(State);
  ASSERT_TRUE(Full);
  EXPECT_TRUE(
      std::equal(Widths->begin(), Widths->end(), Full->begin(), Full->end()));
}

TEST_F(SessionCAPITest, UnsizedWidthsFollowBranchesPastANoReturnPath) {
  using namespace neverd;
  using Access = sdk::SessionTestAccess;
  auto &State = *sdk::toSession(Session);
  auto &Img = State.Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Entry = 0x1000;
  Segment Text;
  Text.VA = Img.Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {0x75, 0x0c,                      // jne 0x100e
               0xe8, 0x19, 0,    0,    0,       // call abort
               0x8b, 0x05, 0,    0x30, 0,    0, // unreachable dword load
               0xc3, 0x0f, 0xb6, 0x05, 0,    0x40, 0, 0, // byte load
               0x75, 0xe9,                               // jne 0x1000
               0x66, 0x89, 0x05, 0,    0x50, 0,    0,    // word store
               0xc3, 0xcc, 0xc3};
  Text.Size = Text.FileSz = Text.Data.size();
  Img.Segments.push_back(std::move(Text));
  Img.Symbols.push_back(Symbol::makeFunc(Img.Entry, 0));
  auto Stop = Symbol::makeFunc(0x1020, 1);
  Stop.Name = "abort";
  Img.Symbols.push_back(std::move(Stop));
  State.Loaded = true;
  Access::resetFunctions(State);
  State.Functions = {{Img.Entry, 0, "reader"}, {0x1020, 1, "abort"}};
  // Only a stated extent includes the load following the non-returning
  // call. With no extent the taken arm and its loop are still reachable.
  for (unsigned Size : {0u, 0x1fu, 0u}) {
    State.Functions.front().Size = Size;
    const auto *Widths = Access::dataAccessWidths(State);
    ASSERT_NE(Widths, nullptr);
    if (Size)
      EXPECT_EQ(Widths->at(0x400d), 4u);
    else
      EXPECT_FALSE(Widths->at(0x400d));
    EXPECT_EQ(Widths->at(0x5015), 1u);
    EXPECT_EQ(Widths->at(0x601e), 2u);
    const auto Full = Access::collectDataAccessWidths(State);
    ASSERT_TRUE(Full);
    EXPECT_TRUE(
        std::equal(Widths->begin(), Widths->end(), Full->begin(), Full->end()));
  }
}

TEST_F(SessionCAPITest, ShortX86TailsKeepTheirOwnAddressAndLength) {
  using namespace neverd;
  using Access = sdk::SessionTestAccess;
  auto &State = *sdk::toSession(Session);
  auto &Img = State.Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Entry = 0x1000;
  Segment Text;
  Text.VA = Img.Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  // A register-based load and a fixed load share the opcode and ModR/M.
  // The first body ends with exactly seven bytes left for the fixed load.
  // The next body's final zero exists in the segment, outside its extent.
  Text.Data = {0x90, 0x8b, 0x04, 0x21, 0x90, 0x8b, 0x04, 0x25, 0, 0x20,
               0,    0,    0x8b, 0x04, 0x25, 0,    0x30, 0,    0};
  Text.Size = Text.FileSz = Text.Data.size();
  Img.Segments.push_back(std::move(Text));
  Img.Symbols.push_back(Symbol::makeFunc(Img.Entry, 12));
  Img.Symbols.push_back(Symbol::makeFunc(Img.Entry + 12, 6));
  State.Loaded = true;
  Access::resetFunctions(State);
  const auto *Widths = Access::dataAccessWidths(State);
  ASSERT_NE(Widths, nullptr);
  EXPECT_EQ(Widths->at(0x2000), 4u);
  EXPECT_FALSE(Widths->at(0x3000));
  const auto Full = Access::collectDataAccessWidths(State);
  ASSERT_TRUE(Full);
  EXPECT_TRUE(
      std::equal(Widths->begin(), Widths->end(), Full->begin(), Full->end()));
}

TEST_F(SessionCAPITest, DataAccessWidthsRespectCode32Transition) {
  using namespace neverd;
  auto &State = *sdk::toSession(Session);
  auto &Img = State.Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Base = Img.Entry = 0x345000;
  Img.ELFMetadata.emplace();
  Img.ELFMetadata->XenPhysical32Entry =
      ELFImageMetadata::XenEntry{Img.Entry, 0x24000};
  Segment Text;
  Text.VA = Img.Entry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  // 48 is a standalone DEC before the far transfer. Reusing that length
  // in long mode drops REX.W and narrows the RIP-relative load.
  Text.Data = {0x48, 0x8b, 0x05, 0,    0x60, 0x34, 0, 0xea, 0x0e, 0x40, 0x02, 0,
               0x18, 0,    0x48, 0x8b, 0x05, 0x30, 0, 0,    0,    0xc3};
  Text.Size = Text.FileSz = Text.Data.size();
  Section Init;
  Init.Name = ".init.text";
  Init.VA = Text.VA;
  Init.Flags = Text.Flags;
  Init.Size = Init.FileSz = Text.Size;
  Img.Sections.push_back(Init);
  for (const char *Name : {"__ex_table", ".altinstructions"}) {
    Section S;
    S.Name = Name;
    Img.Sections.push_back(S);
  }
  Img.Symbols.push_back(Symbol::makeFunc(Img.Entry, Text.Size));
  Img.Segments.push_back(std::move(Text));
  State.Loaded = true;
  sdk::SessionTestAccess::resetFunctions(State);
  const auto *Widths = sdk::SessionTestAccess::dataAccessWidths(State);
  ASSERT_NE(Widths, nullptr);
  EXPECT_EQ(Widths->at(Img.Entry + 0x45), 8u);
  const auto Full = sdk::SessionTestAccess::collectDataAccessWidths(State);
  ASSERT_TRUE(Full);
  EXPECT_TRUE(
      std::equal(Widths->begin(), Widths->end(), Full->begin(), Full->end()));
}

TEST(InstructionDataAccesses, ScalarFilterAgreesWithCompleteLowIR) {
  for (auto Architecture : {neverd::Arch::X86, neverd::Arch::X64}) {
    neverd::BinaryImage Image;
    Image.Arch = Architecture;
    Image.Bits = Architecture == neverd::Arch::X86 ? neverd::Bitness::Bits32
                                                   : neverd::Bitness::Bits64;
    Image.Format = neverd::BinaryFormat::COFF;
    neverd::Segment Code;
    Code.VA = 0x1000;
    Code.Flags =
        neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
    // Independent encoded forms include scalar registers, immediate addresses,
    // absolute/RIP-relative loads, RMW, segment offsets and implicit stack and
    // string operands. The random suffix probes prefixes and rarer forms.
    Code.Data = {0x31, 0xc0, 0x89, 0xd8, 0x83, 0xc0, 0x01, 0xb8, 0x00, 0x30,
                 0x00, 0x00, 0x48, 0x8b, 0x05, 0x10, 0x00, 0x00, 0x00, 0x83,
                 0x05, 0x10, 0x00, 0x00, 0x00, 0x01, 0x65, 0x48, 0x8b, 0x04,
                 0x25, 0x88, 0x01, 0x00, 0x00, 0x50, 0x58, 0xa4, 0xf3, 0xa5,
                 0xc3, 0x89, 0x44, 0x24, 0x10,        // mov [sp+16], eax
                 0x83, 0x45, 0xfc, 0x01,              // add dword [bp-4], 1
                 0x8b, 0x44, 0x8d, 0x04,              // mov eax, [bp+cx*4+4]
                 0x64, 0x8b, 0x45, 0x08,              // mov eax, fs:[bp+8]
                 0x67, 0x8b, 0x46, 0x04,              // address-size override
                 0x8d, 0x05, 0x10, 0x00, 0x00, 0x00}; // lea, no data read
    uint64_t State = 0x9e3779b97f4a7c15ULL;
    for (unsigned I = 0; I != 65536; ++I) {
      State ^= State << 13;
      State ^= State >> 7;
      State ^= State << 17;
      Code.Data.push_back(static_cast<uint8_t>(State));
    }
    Code.Size = Code.FileSz = Code.Data.size();
    Image.Segments.push_back(std::move(Code));
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image));
    using Access = neverd::sdk::SessionTestAccess;
    const auto &Bytes = Image.Segments.front().Data;
    // An absolute SIB displacement supplies the complete address in both
    // modes. It must survive the filter with its exact four-byte width.
    const std::array<uint8_t, 7> Absolute = {0x8b, 0x04, 0x25, 0x00,
                                             0x30, 0x00, 0x00};
    neverd::DecodedInsn Load;
    ASSERT_EQ(Decoder.decodeOne(Absolute.data(), Absolute.size(), 0x1000, Load),
              int(Absolute.size()));
    const std::vector<std::pair<neverd_va_t, unsigned>> Expected = {
        {0x3000, 4}};
    EXPECT_EQ(Access::instructionDataAccesses(Image, Decoder, Load, false),
              Expected);
    EXPECT_EQ(Access::instructionDataAccesses(Image, Decoder, Load, true),
              Expected);
    unsigned Decoded = 0;
    for (size_t Offset = 0; Offset < Bytes.size();) {
      neverd::DecodedInsn Insn;
      const int Size = Decoder.decodeOne(
          Bytes.data() + Offset, Bytes.size() - Offset, 0x1000 + Offset, Insn);
      if (Size <= 0) {
        ++Offset;
        continue;
      }
      EXPECT_EQ(Access::instructionDataAccesses(Image, Decoder, Insn, true),
                Access::instructionDataAccesses(Image, Decoder, Insn, false))
          << static_cast<unsigned>(Architecture) << ':' << Offset << ':'
          << Insn.Id;
      Offset += Size;
      ++Decoded;
    }
    EXPECT_GT(Decoded, 10000u);
  }
}

TEST(InstructionDataAccesses, TransfersAndUpdatesKeepTheirMemoryAccesses) {
  using Access = neverd::sdk::SessionTestAccess;
  using neverd::Arch;
  const auto Check = [](Arch Target, std::vector<uint8_t> Code, bool HasMemory,
                        unsigned UpdateBytes = 0) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    SCOPED_TRACE(::testing::PrintToString(Code));
    neverd::BinaryImage Image;
    Image.Arch = Target;
    Image.Bits =
        Target == Arch::X64 ? neverd::Bitness::Bits64 : neverd::Bitness::Bits32;
    if (Target == Arch::ARM)
      Image.Mode = neverd::InstructionMode::ARM;
    Image.Format = neverd::BinaryFormat::ELF;
    neverd::Segment Text;
    Text.VA = 0x1000;
    Text.Flags =
        neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
    Text.Data = Code;
    Text.Data.resize(0x30);
    Text.Size = Text.FileSz = Text.Data.size();
    Image.Segments.push_back(std::move(Text));
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image));
    neverd::DecodedInsn Insn;
    ASSERT_EQ(Decoder.decodeOne(Code.data(), Code.size(), 0x1000, Insn),
              int(Code.size()));
    SCOPED_TRACE(Insn.Id);
    const auto All =
        Access::instructionDataAccesses(Image, Decoder, Insn, false);
    EXPECT_EQ(!All.empty(), HasMemory);
    for (const auto &Ref : All)
      EXPECT_EQ(Ref.first, 0x1020u);
    EXPECT_EQ(Access::instructionDataAccesses(Image, Decoder, Insn, true), All);
    if (UpdateBytes) {
      const auto Flow = Access::instructionFlow(Image, Decoder, Insn);
      ASSERT_EQ(All.size(), 2u);
      EXPECT_EQ(All[0].second, UpdateBytes);
      EXPECT_EQ(All[1].second, UpdateBytes);
      ASSERT_GE(Flow.Refs.size(), 2u);
      EXPECT_EQ(Flow.Refs[0].Kind, "read");
      EXPECT_EQ(Flow.Refs[1].Kind, "write");
    }
  };
  // Calls by address, by register and through a fixed slot.
  Check(Arch::X64, {0xe8, 0x1b, 0, 0, 0}, false);
  Check(Arch::X64, {0xff, 0xd0}, false);
  Check(Arch::X64, {0xff, 0x15, 0x1a, 0, 0, 0}, true);
  Check(Arch::X64, {0xff, 0x25, 0x1a, 0, 0, 0}, true);
  Check(Arch::X64, {0x75, 0x1e}, false);
  // Only the explicit stack operands have fixed addresses.
  Check(Arch::X64, {0x68, 0x20, 0x10, 0, 0}, false);
  Check(Arch::X64, {0xff, 0x35, 0x1a, 0, 0, 0}, true);
  Check(Arch::X64, {0x8f, 0x05, 0x1a, 0, 0, 0}, true);
  // EIP-relative and no-index SIB references are fixed. REX.X turns
  // the same SIB bits into an R12 index with unknown value.
  Check(Arch::X64, {0x67, 0x8b, 0x05, 0x19, 0, 0, 0}, true);
  Check(Arch::X64, {0x8b, 0x04, 0xa5, 0x20, 0x10, 0, 0}, true);
  Check(Arch::X64, {0x42, 0x8b, 0x04, 0xa5, 0x20, 0x10, 0, 0}, false);
  Check(Arch::X64, {0x8b, 0x80, 0x20, 0x10, 0, 0}, false);
  Check(Arch::X86, {0x67, 0x8b, 0x06, 0x20, 0x10}, true);
  Check(Arch::X86, {0x67, 0x8b, 0x80, 0x20, 0x10}, false);
  // A scalar vector load may use RIP, a displacement alone or a real R12
  // index. The other vector operands below do not name fixed storage.
  Check(Arch::X64, {0xf3, 0x0f, 0x10, 0x05, 0x18, 0, 0, 0}, true);
  Check(Arch::X86, {0xf3, 0x0f, 0x10, 0x04, 0x25, 0x20, 0x10, 0, 0}, true);
  Check(Arch::X64, {0xf3, 0x42, 0x0f, 0x10, 0x04, 0xa5, 0x20, 0x10, 0, 0},
        false);
  Check(Arch::X64, {0x0f, 0x11, 0x44, 0x24, 0x20}, false);
  Check(Arch::X64, {0xc5, 0xf8, 0x58, 0xc1}, false);
  Check(Arch::X64, {0x0f, 0x1f, 0x05, 0x19, 0, 0, 0}, false);
  // Conditional moves and updates still read a fixed operand.
  Check(Arch::X64, {0x0f, 0x44, 0x05, 0x19, 0, 0, 0}, true);
  Check(Arch::X64, {0x0f, 0xc1, 0x05, 0x19, 0, 0, 0}, true, 4);
  Check(Arch::X64, {0x0f, 0xb1, 0x48, 0x20}, false);
  Check(Arch::X64, {0x0f, 0xa3, 0x48, 0x20}, false);
  // LOCK XADD, XCHG and LOCK CMPXCHG each lower to one memory operation
  // with both a read and a possible write at the same address.
  Check(Arch::X64, {0xf0, 0x0f, 0xc1, 0x05, 0x18, 0, 0, 0}, true, 4);
  Check(Arch::X86, {0x66, 0x87, 0x05, 0x20, 0x10, 0, 0}, true, 2);
  Check(Arch::X64, {0x48, 0x87, 0x05, 0x19, 0, 0, 0}, true, 8);
  Check(Arch::X64, {0xf0, 0x0f, 0xb0, 0x0d, 0x18, 0, 0, 0}, true, 1);
  Check(Arch::X64, {0xf0, 0x0f, 0xc1, 0x40, 0x20}, false);
  Check(Arch::X64, {0x65, 0x87, 0x04, 0x25, 0x20, 0x10, 0, 0}, false);
  // Locked logic returns flags, and a locked bit operation returns the old
  // bit. Neither result describes the size of the updated memory word.
  Check(Arch::X64, {0xf0, 0x20, 0x0d, 0x19, 0, 0, 0}, true, 1);
  Check(Arch::X64, {0xf0, 0x48, 0x09, 0x0d, 0x18, 0, 0, 0}, true, 8);
  Check(Arch::X86, {0xf0, 0x66, 0x31, 0x0d, 0x20, 0x10, 0, 0}, true, 2);
  Check(Arch::X64, {0xf0, 0x0f, 0xba, 0x2d, 0x17, 0, 0, 0, 3}, true, 4);
  // A register bit index can move the access into a different word.
  Check(Arch::X64, {0xf0, 0x0f, 0xab, 0x0d, 0x18, 0, 0, 0}, false);
  // AADD has no result. CMPccXADD conditionally changes memory.
  Check(Arch::X64, {0x48, 0x0f, 0x38, 0xfc, 0x0d, 0x17, 0, 0, 0}, true, 8);
  Check(Arch::X64, {0xc4, 0xe2, 0x69, 0xe4, 0x0d, 0x17, 0, 0, 0}, true, 4);
  Check(Arch::X86, {0x26, 0x0f, 0x38, 0xfc, 0x0d, 0x20, 0x10, 0, 0}, false);
  // Read-modify-write followed by flag calculations. A conditional ARM
  // load still reads its literal even with a guarded destination.
  Check(Arch::X64, {0x83, 0x05, 0x19, 0, 0, 0, 1}, true);
  Check(Arch::ARM, {0x18, 0x00, 0x9f, 0x15}, true);
}

TEST_F(SessionCAPITest, DataAccessWidthsWaitForAnImageDataConsumer) {
  std::string Bytes = accessWidthCacheELF();
  // The second function returns a scalar, while the first still reads an
  // unnamed qword. A later data view must see the complete image inventory.
  Bytes.replace(DataELFEntry - DataELFBase + 0x20, 6,
                std::string("\xb8\x2a\x00\x00\x00\xc3", 6));
  const auto Input = write("deferred-widths.elf", Bytes);
  for (int Route : {0, 1, 2}) {
    SCOPED_TRACE(Route);
    auto Emit = [&](neverd_session_t State, neverd_va_t Entry) {
      return takeString(Route
                            ? neverd_decompile_llvm_ex(State, Entry, Route - 1)
                            : neverd_decompile(State, Entry));
    };
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    seedAccessWidthFunctions(Session);
    auto &State = *neverd::sdk::toSession(Session);
    ASSERT_FALSE(State.AccessWidths);
    const auto Scalar = Emit(Session, DataELFEntry + 0x20);
    ASSERT_FALSE(Scalar.empty()) << takeString(neverd_last_error(Session));
    EXPECT_TRUE(Scalar.find("42") != std::string::npos ||
                Scalar.find("0x2A") != std::string::npos)
        << Scalar;
    EXPECT_TRUE(State.NativeFunctionsSynchronized);
    EXPECT_FALSE(State.AccessWidths);
    EXPECT_EQ(Emit(Session, DataELFEntry + 0x20), Scalar);
    EXPECT_FALSE(State.AccessWidths);

    const auto Data = Emit(Session, DataELFEntry);
    ASSERT_FALSE(Data.empty()) << takeString(neverd_last_error(Session));
    // LLVMC can name the shared original-image backing without asking for
    // per-object widths. HighC's qword name requires the full inventory.
    if (Route == 0) {
      ASSERT_TRUE(State.AccessWidths);
      EXPECT_EQ(State.AccessWidths->at(DataELFData), 8u);
      EXPECT_NE(Data.find("qword_401000"), std::string::npos) << Data;
    }
    // Resolving the inventory explicitly must not change either source,
    // including navigation back from a data-using function.
    ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
    EXPECT_EQ(Emit(Session, DataELFEntry + 0x20), Scalar);
    EXPECT_EQ(Emit(Session, DataELFEntry), Data);

    std::unique_ptr<void, decltype(&neverd_session_destroy)> Eager(
        neverd_session_create(), neverd_session_destroy);
    ASSERT_EQ(neverd_session_load(Eager.get(), Input.c_str()), 1);
    seedAccessWidthFunctions(Eager.get());
    ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(
                  *neverd::sdk::toSession(Eager.get())),
              nullptr);
    EXPECT_EQ(Emit(Eager.get(), DataELFEntry), Data);
    EXPECT_EQ(Emit(Eager.get(), DataELFEntry + 0x20), Scalar);
  }
}

TEST_F(SessionCAPITest, AnalysisCacheLimitSurvivesLoadsAndIsSessionLocal) {
  const auto Input = write("cache.elf", accessWidthCacheELF());
  std::unique_ptr<void, decltype(&neverd_session_destroy)> Plain(
      neverd_session_create(), neverd_session_destroy);
  const auto Limit = [](neverd_session_t S) {
    return neverd::PipelineTestPeer::retentionLimit(
        neverd::sdk::toSession(S)->AnalysisCache);
  };
  constexpr size_t Budget = 1u << 20;
  const auto Default = Limit(Plain.get());
  EXPECT_EQ(neverd_session_set_analysis_cache_limit(Session, 1), 0);
  ASSERT_EQ(neverd_session_set_analysis_cache_limit(Session, Budget), 1);
  ASSERT_EQ(neverd_session_set_analysis_cache_limit(Session, 0), 1);
  EXPECT_EQ(Limit(Session), Default);
  ASSERT_EQ(neverd_session_set_analysis_cache_limit(Session, Budget), 1);
  ASSERT_EQ(neverd_session_load(Plain.get(), Input.c_str()), 1);
  seedAccessWidthFunctions(Plain.get());
  const auto Expected = takeString(neverd_decompile(Plain.get(), DataELFEntry));
  ASSERT_FALSE(Expected.empty());
  for (int I = 0; I < 2; ++I) {
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    seedAccessWidthFunctions(Session);
    EXPECT_EQ(neverd_session_set_analysis_cache_limit(Session, 0), 0);
    EXPECT_EQ(takeString(neverd_decompile(Session, DataELFEntry)), Expected);
    EXPECT_EQ(Limit(Session), Budget);
    EXPECT_EQ(Limit(Plain.get()), Default);
  }
}

TEST_F(SessionCAPITest, WarmingScansTheDataAccessWidthsTheFirstViewReads) {
  const auto Input = write("widths.elf", accessWidthCacheELF());
  std::string Cold;
  {
    neverd_session_t Plain = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Plain, Input.c_str()), 1);
    seedAccessWidthFunctions(Plain);
    Cold = takeString(neverd_decompile(Plain, DataELFEntry));
    neverd_session_destroy(Plain);
  }
  ASSERT_FALSE(Cold.empty());
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  seedAccessWidthFunctions(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_FALSE(State.AccessWidths);
  auto Page = llvm::json::parse(
      takeString(neverd_warm_functions_json(Session, 0, 4096)));
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_NE(Page->getAsObject(), nullptr);
  EXPECT_EQ(Page->getAsObject()->getBoolean("available"), true);
  // Warming scanned them as the first decompile would, which reads them.
  ASSERT_TRUE(State.AccessWidths);
  EXPECT_EQ(State.AccessWidths->at(DataELFData), 8u);
  const auto *Storage = &*State.AccessWidths->begin();
  EXPECT_EQ(takeString(neverd_decompile(Session, DataELFEntry)), Cold);
  ASSERT_TRUE(State.AccessWidths);
  EXPECT_EQ(&*State.AccessWidths->begin(), Storage);
}

TEST_F(SessionCAPITest, InitialViewWarmsDependenciesAndLeavesPagingInOrder) {
  // A leaf, a caller that reaches both leaves, and the other leaf.
  constexpr size_t Stride = 0x20;
  std::string Code(3 * Stride, '\xcc');
  Code[0] = Code[2 * Stride] = '\xc3';
  static constexpr char Calls[] =
      "\xe8\xdb\xff\xff\xff\xe8\x16\x00\x00\x00\xc3";
  Code.replace(Stride, sizeof(Calls) - 1, Calls, sizeof(Calls) - 1);
  const auto Path = write("initial-views.elf", makeDataELF("data", Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  for (size_t I = 0; I != 3; ++I)
    State.Img.Symbols.push_back(
        neverd::Symbol::makeFunc(DataELFEntry + I * Stride, Stride));
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  const auto checkNext = [&](const char *Raw, neverd_va_t Expected,
                             std::optional<neverd_va_t> Initial) {
    auto Page = llvm::json::parse(takeString(Raw));
    ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
    ASSERT_NE(Page->getAsObject(), nullptr);
    const auto Next = Page->getAsObject()->getString("next_entry");
    ASSERT_TRUE(Next);
    uint64_t Address;
    ASSERT_FALSE(Next->getAsInteger(0, Address));
    EXPECT_EQ(Address, Expected);
    const auto Chosen = Page->getAsObject()->getString("initial_entry");
    ASSERT_EQ(Chosen.has_value(), Initial.has_value());
    if (Initial) {
      ASSERT_FALSE(Chosen->getAsInteger(0, Address));
      EXPECT_EQ(Address, *Initial);
    }
  };
  checkNext(neverd_warm_initial_view_json(Session), DataELFEntry + 2 * Stride,
            DataELFEntry + Stride);
  checkNext(neverd_warm_functions_json(Session, 0, 1), DataELFEntry + Stride,
            std::nullopt);
}

TEST_F(SessionCAPITest, PreparedCallSummariesAgreeWithEachAnalysisClosure) {
  // caller -> f1 -> ... -> fN, each passing its argument registers on, and
  // fN reads RDX, beyond the former four-call cutoff. Both the selected
  // closure and the image-wide summaries must reach that argument read.
  constexpr unsigned Chain = 9;
  constexpr unsigned Stride = 0x20;
  std::string Code((Chain + 1) * Stride, '\xcc');
  // sub rsp, 8; call next; add rsp, 8; ret
  static constexpr char Forward[] =
      "\x48\x83\xec\x08\xe8\x17\x00\x00\x00\x48\x83\xc4\x08\xc3";
  for (unsigned I = 0; I < Chain; ++I)
    Code.replace(I * Stride, sizeof(Forward) - 1, Forward, sizeof(Forward) - 1);
  // mov rax, rdx; ret
  Code.replace(Chain * Stride, 4, "\x48\x89\xd0\xc3", 4);
  const auto Path =
      write("summaries.elf", makeNativeELF(false, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  const auto Entry = neverd_session_entry_addr(Session);
  for (unsigned I = 0; I <= Chain; ++I)
    State.Img.Symbols.push_back(
        neverd::Symbol::makeFunc(Entry + I * Stride, Stride));
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  const std::string Closure = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Closure.empty());
  ASSERT_TRUE(State.PipeRan);
  auto Page = llvm::json::parse(
      takeString(neverd_warm_functions_json(Session, 0, 4096)));
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_NE(Page->getAsObject(), nullptr);
  EXPECT_EQ(Page->getAsObject()->getBoolean("call_summaries"), true);
  auto Reply = llvm::json::parse(
      takeString(neverd_prepare_call_summaries_json(Session)));
  ASSERT_TRUE(bool(Reply)) << llvm::toString(Reply.takeError());
  ASSERT_NE(Reply->getAsObject(), nullptr);
  EXPECT_EQ(Reply->getAsObject()->getBoolean("available"), true);
  EXPECT_EQ(Reply->getAsObject()->getBoolean("ready"), true);
  EXPECT_FALSE(State.PipeRan);
  const std::string Prepared = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Prepared.empty());
  EXPECT_EQ(Prepared, Closure);
  // Another session that prepares them first prints the same.
  neverd_session_t Fresh = neverd_session_create();
  const auto Destroy =
      llvm::make_scope_exit([&] { neverd_session_destroy(Fresh); });
  ASSERT_EQ(neverd_session_load(Fresh, Path.c_str()), 1);
  auto &FreshState = *neverd::sdk::toSession(Fresh);
  for (unsigned I = 0; I <= Chain; ++I)
    FreshState.Img.Symbols.push_back(
        neverd::Symbol::makeFunc(Entry + I * Stride, Stride));
  neverd::sdk::SessionTestAccess::resetFunctions(FreshState);
  ASSERT_FALSE(takeString(neverd_prepare_call_summaries_json(Fresh)).empty());
  EXPECT_EQ(takeString(neverd_decompile(Fresh, Entry)), Prepared);
}

TEST_F(SessionCAPITest, PrefilledCalleesLeaveEachAnalysisAsItWas) {
  // The chain of PreparedCallSummariesAgreeWithEachAnalysisClosure: each
  // function calls the next, which the image's summaries list as callees.
  constexpr unsigned Chain = 9;
  constexpr unsigned Stride = 0x20;
  std::string Code((Chain + 1) * Stride, '\xcc');
  static constexpr char Forward[] =
      "\x48\x83\xec\x08\xe8\x17\x00\x00\x00\x48\x83\xc4\x08\xc3";
  for (unsigned I = 0; I < Chain; ++I)
    Code.replace(I * Stride, sizeof(Forward) - 1, Forward, sizeof(Forward) - 1);
  Code.replace(Chain * Stride, 4, "\x48\x89\xd0\xc3", 4);
  const auto Path =
      write("prefill.elf", makeNativeELF(false, 0x400000, {}, Code));
  const auto Load = [&](neverd_session_t Into) {
    ASSERT_EQ(neverd_session_load(Into, Path.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Into);
    const auto Entry = neverd_session_entry_addr(Into);
    for (unsigned I = 0; I <= Chain; ++I)
      State.Img.Symbols.push_back(
          neverd::Symbol::makeFunc(Entry + I * Stride, Stride));
    neverd::sdk::SessionTestAccess::resetFunctions(State);
  };
  const auto Prefill = [&](int First, int Max) {
    auto Reply = llvm::json::parse(
        takeString(neverd_prefill_callees_json(Session, First, Max)));
    EXPECT_TRUE(bool(Reply)) << llvm::toString(Reply.takeError());
    return Reply ? *Reply : llvm::json::Value(nullptr);
  };
  Load(Session);
  const auto Entry = neverd_session_entry_addr(Session);
  // Without the image's summaries there is nothing to read the callees under.
  const auto Before = Prefill(0, 64);
  ASSERT_NE(Before.getAsObject(), nullptr);
  EXPECT_EQ(Before.getAsObject()->getBoolean("available"), false);
  EXPECT_EQ(Before.getAsObject()->getInteger("prepared"), 0);
  ASSERT_FALSE(takeString(neverd_prepare_call_summaries_json(Session)).empty());
  // A page continues where it stopped; the last ends the order.
  const auto First = Prefill(0, 1);
  ASSERT_NE(First.getAsObject(), nullptr);
  EXPECT_EQ(First.getAsObject()->getBoolean("available"), true);
  EXPECT_LE(First.getAsObject()->getInteger("prepared").value_or(2), 1);
  EXPECT_EQ(First.getAsObject()->getInteger("next"), 1);
  const auto Rest = Prefill(1, 4096);
  ASSERT_NE(Rest.getAsObject(), nullptr);
  EXPECT_EQ(Rest.getAsObject()->getBoolean("available"), true);
  EXPECT_EQ(Rest.getAsObject()->getBoolean("full"), false);
  ASSERT_NE(Rest.getAsObject()->get("next"), nullptr);
  EXPECT_EQ(*Rest.getAsObject()->get("next"), llvm::json::Value(nullptr));
  const std::string Prefilled = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Prefilled.empty());
  // A session that reads its callees as it decompiles prints the same.
  neverd_session_t Fresh = neverd_session_create();
  const auto Destroy =
      llvm::make_scope_exit([&] { neverd_session_destroy(Fresh); });
  Load(Fresh);
  ASSERT_FALSE(takeString(neverd_prepare_call_summaries_json(Fresh)).empty());
  EXPECT_EQ(takeString(neverd_decompile(Fresh, Entry)), Prefilled);
}

TEST_F(SessionCAPITest, SolvedCalleeSignaturesLeaveEachAnalysisAsItWas) {
  // PrefilledCalleesLeaveEachAnalysisAsItWas on an x64 COFF image, whose
  // prefill goes on to solve the signatures of the bodies it read image-wide
  // (stepGlobalCalleeSignatures) before its cursor ends.
  constexpr unsigned Chain = 9;
  constexpr unsigned Stride = 0x20;
  std::string Code((Chain + 1) * Stride, '\xcc');
  static constexpr char Forward[] =
      "\x48\x83\xec\x08\xe8\x17\x00\x00\x00\x48\x83\xc4\x08\xc3";
  for (unsigned I = 0; I < Chain; ++I)
    Code.replace(I * Stride, sizeof(Forward) - 1, Forward, sizeof(Forward) - 1);
  Code.replace(Chain * Stride, 4, "\x48\x89\xd0\xc3", 4);
  const auto Path = write("prefill.exe", makePE64(Code));
  const auto Load = [&](neverd_session_t Into) {
    ASSERT_EQ(neverd_session_load(Into, Path.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Into);
    const auto Entry = neverd_session_entry_addr(Into);
    for (unsigned I = 0; I <= Chain; ++I)
      State.Img.Symbols.push_back(
          neverd::Symbol::makeFunc(Entry + I * Stride, Stride));
    neverd::sdk::SessionTestAccess::resetFunctions(State);
  };
  const auto Prefill = [&](int64_t First, int Max) {
    auto Reply = llvm::json::parse(takeString(
        neverd_prefill_callees_json(Session, static_cast<int>(First), Max)));
    EXPECT_TRUE(bool(Reply)) << llvm::toString(Reply.takeError());
    return Reply ? *Reply : llvm::json::Value(nullptr);
  };
  Load(Session);
  const auto Entry = neverd_session_entry_addr(Session);
  ASSERT_FALSE(takeString(neverd_prepare_call_summaries_json(Session)).empty());
  // The order's last page hands the cursor to the solve, which ends it.
  auto Page = Prefill(0, 4096);
  unsigned SolveSteps = 0;
  for (;;) {
    const auto *Object = Page.getAsObject();
    ASSERT_NE(Object, nullptr);
    EXPECT_EQ(Object->getBoolean("available"), true);
    const auto *Following = Object->get("next");
    ASSERT_NE(Following, nullptr);
    if (*Following == llvm::json::Value(nullptr))
      break;
    ASSERT_LT(++SolveSteps, 1000u);
    const auto Cursor = Following->getAsInteger();
    ASSERT_TRUE(Cursor.has_value());
    Page = Prefill(*Cursor, 4096);
  }
  EXPECT_GT(SolveSteps, 0u);
  const std::string Solved = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Solved.empty());
  // A session that reads its callees as it decompiles prints the same.
  neverd_session_t Fresh = neverd_session_create();
  const auto Destroy =
      llvm::make_scope_exit([&] { neverd_session_destroy(Fresh); });
  Load(Fresh);
  ASSERT_FALSE(takeString(neverd_prepare_call_summaries_json(Fresh)).empty());
  EXPECT_EQ(takeString(neverd_decompile(Fresh, Entry)), Solved);
}

TEST_F(SessionCAPITest, AViewAfterAnEditRunsItsOwnFunctionAlone) {
  // Three functions that each return.
  constexpr unsigned Stride = 0x10;
  std::string Code(3 * Stride, '\xcc');
  for (unsigned I = 0; I < 3; ++I)
    Code.replace(I * Stride, 4, "\x48\x89\xc8\xc3", 4);
  const auto Path = write("edit-selection.exe", makePE64(Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  const auto Entry = neverd_session_entry_addr(Session);
  for (unsigned I = 0; I < 3; ++I)
    State.Img.Symbols.push_back(
        neverd::Symbol::makeFunc(Entry + I * Stride, Stride));
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  ASSERT_FALSE(takeString(neverd_decompile(Session, Entry)).empty());
  ASSERT_EQ(
      neverd_func_edit(Session, Entry + Stride,
                       R"J({"type":"long long second(long long value)"})J"),
      0)
      << neverd_last_error(Session);
  // The edit let the result go, and what it selected with it.
  ASSERT_FALSE(
      takeString(neverd_decompile(Session, Entry + 2 * Stride)).empty());
  EXPECT_EQ(State.OnlyFunctionEntries,
            (std::set<neverd::va_t>{Entry + 2 * Stride}));
  // A restriction stays what it is.
  neverd_session_restrict_function(Session, Entry);
  ASSERT_FALSE(takeString(neverd_decompile(Session, Entry)).empty());
  EXPECT_EQ(State.OnlyFunctionEntries, (std::set<neverd::va_t>{Entry}));
  ASSERT_EQ(neverd_func_edit(Session, Entry + Stride,
                             R"J({"type":"long long second(void)"})J"),
            0);
  ASSERT_FALSE(takeString(neverd_decompile(Session, Entry)).empty());
  EXPECT_EQ(State.OnlyFunctionEntries, (std::set<neverd::va_t>{Entry}));
}

TEST_F(SessionCAPITest, ThePrintedSignatureOfAHeadersLongReadsBack) {
  // The image's own DbgBreakPointWithStatus, whose Windows declaration takes
  // a ULONG: the decompiler prints the header's unsigned long as it keeps its
  // name on its target, and a parameter's new type reads that signature back.
  std::string Code(0x20, '\xcc');
  // mov eax,ecx; ret
  Code.replace(0, 3, "\x89\xc8\xc3", 3);
  const auto Path = write("status.exe", makePE64(Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  const auto Entry = neverd_session_entry_addr(Session);
  auto Status = neverd::Symbol::makeFunc(Entry, 0x20);
  Status.Name = "DbgBreakPointWithStatus";
  Status.Origin = neverd::NameOrigin::Stated;
  State.Img.Symbols.push_back(Status);
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  const std::string Text = takeString(neverd_decompile(Session, Entry));
  ASSERT_NE(Text.find("__builtin_choose_expr(sizeof(unsigned long) == 4"),
            std::string::npos)
      << Text;
  // The signature reads as printed.
  auto Printed = llvm::json::parse(
      takeString(neverd_func_type_json(Session, Entry, nullptr)));
  ASSERT_TRUE(bool(Printed)) << llvm::toString(Printed.takeError());
  ASSERT_NE(Printed->getAsObject(), nullptr)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(Printed->getAsObject()->getArray("problems"), nullptr)
      << Printed->getAsObject()->getString("declaration").value_or("").str();
  const llvm::json::Array *Parameters =
      Printed->getAsObject()->getArray("parameters");
  ASSERT_NE(Parameters, nullptr);
  EXPECT_EQ(Parameters->size(), 1u);
  auto Reply = llvm::json::parse(takeString(neverd_func_type_json(
      Session, Entry, R"({"parameter":0,"type":"int Count"})")));
  ASSERT_TRUE(bool(Reply)) << llvm::toString(Reply.takeError());
  ASSERT_NE(Reply->getAsObject(), nullptr)
      << takeString(neverd_last_error(Session));
  const std::string Declaration =
      Reply->getAsObject()->getString("declaration").value_or("").str();
  EXPECT_NE(Declaration.find("DbgBreakPointWithStatus(int32_t Count)"),
            std::string::npos)
      << Declaration;
  const std::string Edit =
      llvm::formatv(
          "{0}", llvm::json::Value(llvm::json::Object{{"type", Declaration}}))
          .str();
  EXPECT_EQ(neverd_func_edit(Session, Entry, Edit.c_str()), 0)
      << takeString(neverd_last_error(Session));
}

TEST_F(SessionCAPITest, ARecordedPrototypeSurvivesAnUnavailableBody) {
  constexpr unsigned Stride = 0x10;
  std::string Code(2 * Stride, '\xcc');
  // Both functions have a valid first instruction and an invalid encoding.
  for (unsigned Offset : {0u, Stride})
    Code.replace(Offset, 5, "\x89\xc8\x0f\x04\xc3", 5);
  const auto Path = write("unavailable-body.exe", makePE64(Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  const auto Entry = neverd_session_entry_addr(Session);
  auto Known = neverd::Symbol::makeFunc(Entry, Stride);
  Known.Name = "CloseHandle";
  Known.Origin = neverd::NameOrigin::Stated;
  State.Img.Symbols.push_back(Known);
  State.Img.Symbols.push_back(neverd::Symbol::makeFunc(Entry + Stride, Stride));
  neverd::sdk::SessionTestAccess::resetFunctions(State);

  ASSERT_TRUE(takeString(neverd_decompile(Session, Entry)).empty());
  ASSERT_FALSE(takeString(neverd_last_error(Session)).empty());
  auto Type = llvm::json::parse(
      takeString(neverd_func_type_json(Session, Entry, nullptr)));
  ASSERT_TRUE(bool(Type)) << llvm::toString(Type.takeError());
  ASSERT_NE(Type->getAsObject(), nullptr);
  const auto &Reply = *Type->getAsObject();
  EXPECT_EQ(Reply.getBoolean("stated"), false);
  EXPECT_EQ(Reply.getString("declaration"),
            "WINBOOL CloseHandle(HANDLE hObject)");
  const auto *Parameters = Reply.getArray("parameters");
  ASSERT_TRUE(Parameters && Parameters->size() == 1);
  ASSERT_NE(Parameters->front().getAsObject(), nullptr);
  EXPECT_EQ(Parameters->front().getAsObject()->getString("location"), "rcx");
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
  EXPECT_TRUE(takeString(neverd_decompile(Session, Entry)).empty());
  EXPECT_FALSE(takeString(neverd_last_error(Session)).empty());

  EXPECT_EQ(neverd_func_type_json(Session, Entry + Stride, nullptr), nullptr);
  EXPECT_FALSE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(SessionCAPITest,
       DeclarationPreviewLeavesSolvedAndUnsolvedAnalysisAlone) {
  const auto Path = write("preview.exe", makePE64("\x48\x89\xc8\xc3"));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  auto &State = *neverd::sdk::toSession(Session);
  State.Img.Symbols.push_back(neverd::Symbol::makeFunc(Entry, 4));
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  ASSERT_EQ(
      neverd_func_edit(Session, Entry,
                       R"J({"type":"long long f(long long original_arg)"})J"),
      0);
  const auto Edits = takeString(neverd_functions_json(Session));
  constexpr char Proposal[] = "  long long f(long long proposed_arg)  ";
  struct Read {
    neverd_session_t Session;
    neverd_va_t Entry;
    const std::string &Edits;
    std::string Page, Reads;
  };
  const auto Render = [](void *Context) {
    auto &R = *static_cast<Read *>(Context);
    EXPECT_EQ(neverd_call_summaries_held(R.Session), 0);
    EXPECT_EQ(takeString(neverd_functions_json(R.Session)), R.Edits);
    R.Page =
        takeString(neverd_ir_view_json(R.Session, R.Entry, "source", 0, 200));
    R.Reads = takeString(neverd_user_reads(R.Session));
    EXPECT_EQ(neverd_user_reads_hold(R.Session, R.Reads.c_str()), 1);
  };
  Read Preview{Session, Entry, Edits, {}, {}};
  for (const bool Solved : {false, true}) {
    SCOPED_TRACE(Solved);
    if (Solved)
      ASSERT_FALSE(
          takeString(neverd_prepare_call_summaries_json(Session)).empty());
    ASSERT_EQ(neverd_call_summaries_held(Session), Solved);
    const auto Before =
        takeString(neverd_ir_view_json(Session, Entry, "source", 0, 200));
    ASSERT_NE(Before.find("original_arg"), std::string::npos);
    Preview.Page.clear();
    ASSERT_EQ(neverd_func_preview(Session, Entry, Proposal, Render, &Preview),
              0);
    EXPECT_NE(Preview.Page.find("proposed_arg"), std::string::npos);
    EXPECT_EQ(neverd_user_reads_hold(Session, Preview.Reads.c_str()), 0);
    EXPECT_EQ(neverd_call_summaries_held(Session), Solved);
    EXPECT_EQ(takeString(neverd_functions_json(Session)), Edits);
    EXPECT_EQ(takeString(neverd_ir_view_json(Session, Entry, "source", 0, 200)),
              Before);
  }
  // Invalid input never invokes the reader. A genuine edit, even a parameter
  // rename, still invalidates the solve and makes the preview's reads current.
  const auto ProposedPage = std::move(Preview.Page);
  Preview.Page.clear();
  EXPECT_EQ(
      neverd_func_preview(Session, Entry, "not a function", Render, &Preview),
      -1);
  EXPECT_EQ(neverd_func_preview(Session, Entry,
                                "  long long f(long long original_arg)  ",
                                Render, &Preview),
            -1);
  EXPECT_TRUE(Preview.Page.empty());
  EXPECT_EQ(neverd_call_summaries_held(Session), 1);
  ASSERT_EQ(
      neverd_func_edit(Session, Entry,
                       R"J({"type":"long long f(long long proposed_arg)"})J"),
      0);
  EXPECT_EQ(neverd_call_summaries_held(Session), 0);
  EXPECT_EQ(neverd_user_reads_hold(Session, Preview.Reads.c_str()), 1);
  EXPECT_EQ(takeString(neverd_ir_view_json(Session, Entry, "source", 0, 200)),
            ProposedPage);
}

TEST_F(SessionCAPITest, ADeclarationThatHidesAPrototypeKeepsTheContext) {
  // A caller and the image's own CloseHandle, which the Windows headers
  // declare.
  constexpr unsigned Stride = 0x20;
  std::string Code(2 * Stride, '\xcc');
  // sub rsp,0x28; mov ecx,1; call CloseHandle; add rsp,0x28; ret
  static constexpr char Caller[] = "\x48\x83\xec\x28\xb9\x01\x00\x00\x00\xe8"
                                   "\x12\x00\x00\x00\x48\x83\xc4\x28\xc3";
  Code.replace(0, sizeof(Caller) - 1, Caller, sizeof(Caller) - 1);
  // mov eax,ecx; ret
  Code.replace(Stride, 3, "\x89\xc8\xc3", 3);
  const auto Path = write("hiding.exe", makePE64(Code));
  neverd_va_t Entry = 0;
  const auto Load = [&](neverd_session_t Into) {
    ASSERT_EQ(neverd_session_load(Into, Path.c_str()), 1);
    auto &Loaded = *neverd::sdk::toSession(Into);
    Entry = neverd_session_entry_addr(Into);
    Loaded.Img.Symbols.push_back(neverd::Symbol::makeFunc(Entry, Stride));
    auto Hidden = neverd::Symbol::makeFunc(Entry + Stride, Stride);
    Hidden.Name = "CloseHandle";
    Hidden.Origin = neverd::NameOrigin::Stated;
    Loaded.Img.Symbols.push_back(Hidden);
    neverd::sdk::SessionTestAccess::resetFunctions(Loaded);
  };
  const auto hiding = [](neverd_session_t From) {
    auto Reads = llvm::json::parse(
        takeString(neverd_user_facts_analysis_reads_json(From)));
    EXPECT_TRUE(bool(Reads)) << llvm::toString(Reads.takeError());
    const auto *Object = Reads ? Reads->getAsObject() : nullptr;
    const auto *Hiding =
        Object ? Object->getArray("hiding_prototypes") : nullptr;
    std::vector<std::string> Entries;
    if (Hiding)
      for (const auto &Value : *Hiding)
        Entries.push_back(Value.getAsString().value_or("?").str());
    return Entries;
  };
  // What a session prints of both functions once it holds the summaries.
  const auto printed = [&](neverd_session_t From) {
    EXPECT_FALSE(takeString(neverd_prepare_call_summaries_json(From)).empty());
    return takeString(neverd_decompile(From, Entry)) + "\n" +
           takeString(neverd_decompile(From, Entry + Stride));
  };
  const auto freshly = [&](const char *Edit) {
    neverd_session_t Fresh = neverd_session_create();
    const auto Destroy =
        llvm::make_scope_exit([&] { neverd_session_destroy(Fresh); });
    Load(Fresh);
    if (Edit)
      EXPECT_EQ(neverd_func_edit(Fresh, Entry + Stride, Edit), 0)
          << neverd_last_error(Fresh);
    return printed(Fresh);
  };
  Load(Session);
  auto &State = *neverd::sdk::toSession(Session);
  const std::string Undeclared = printed(Session);
  ASSERT_EQ(neverd_call_summaries_held(Session), 1);
  const auto *Context = State.LocalTypesDbg.get();
  ASSERT_NE(Context, nullptr);
  EXPECT_TRUE(hiding(Session).empty());
  const auto Facts =
      neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache);
  ASSERT_NE(Facts, nullptr);
  // Whether a declaration of it would hide a prototype, before any is stated:
  // CloseHandle's name binds the header's, the caller's binds none.
  const auto hides = [&](neverd_va_t At) {
    auto Reply = llvm::json::parse(takeString(neverd_func_type_json(
        Session, At, R"J({"declaration":"int f(int First)"})J")));
    EXPECT_TRUE(bool(Reply)) << llvm::toString(Reply.takeError());
    const auto *Object = Reply ? Reply->getAsObject() : nullptr;
    return Object ? Object->getBoolean("hides_prototype") : std::nullopt;
  };
  EXPECT_EQ(hides(Entry + Stride), true);
  EXPECT_EQ(hides(Entry), false);

  // The context takes the declaration in place; what analysis read of the
  // prototype it hides goes, and what it read of the bodies stays.
  constexpr char Declaration[] =
      R"J({"type":"int CloseHandle(int First, int Second)"})J";
  ASSERT_EQ(neverd_func_edit(Session, Entry + Stride, Declaration), 0)
      << neverd_last_error(Session);
  EXPECT_EQ(State.LocalTypesDbg.get(), Context);
  EXPECT_EQ(neverd_call_summaries_held(Session), 0);
  EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
  EXPECT_EQ(hiding(Session),
            std::vector<std::string>{neverd::sdk::vaHex(Entry + Stride)});
  const std::string Declared = printed(Session);
  EXPECT_NE(Declared, Undeclared);
  // A session given the declaration before it reads anything prints the same.
  EXPECT_EQ(Declared, freshly(Declaration));

  // Given back, the function reads the header's prototype again.
  ASSERT_EQ(neverd_func_edit(Session, Entry + Stride, R"J({"type":null})J"), 0)
      << neverd_last_error(Session);
  EXPECT_EQ(State.LocalTypesDbg.get(), Context);
  EXPECT_EQ(neverd_call_summaries_held(Session), 0);
  EXPECT_TRUE(hiding(Session).empty());
  EXPECT_EQ(printed(Session), Undeclared);
  EXPECT_EQ(Undeclared, freshly(nullptr));
}

TEST_F(SessionCAPITest, PrefilledSourceStacksLeaveEachAnalysisAsItWas) {
  // A chain of x64 COFF functions that each spill their first argument to its
  // home slot, save RBX, read the argument back and pass it to the next:
  // bodies source stack preparation may follow, which the prefill prepares as
  // it reads them.
  constexpr unsigned Chain = 9;
  constexpr unsigned Stride = 0x20;
  std::string Code((Chain + 1) * Stride, '\xcc');
  // mov [rsp+8],rcx; push rbx; sub rsp,0x20; mov rbx,[rsp+0x30];
  // mov rcx,rbx; call next; add rsp,0x20; pop rbx; ret.
  static constexpr char Spill[] =
      "\x48\x89\x4c\x24\x08\x53\x48\x83\xec\x20\x48\x8b\x5c\x24\x30"
      "\x48\x89\xd9\xe8\x09\x00\x00\x00\x48\x83\xc4\x20\x5b\xc3";
  for (unsigned I = 0; I < Chain; ++I)
    Code.replace(I * Stride, sizeof(Spill) - 1, Spill, sizeof(Spill) - 1);
  Code.replace(Chain * Stride, 4, "\x48\x89\xd0\xc3", 4);
  const auto Path = write("prefill-spill.exe", makePE64(Code));
  std::vector<neverd_va_t> Entries;
  const auto Load = [&](neverd_session_t Into) {
    ASSERT_EQ(neverd_session_load(Into, Path.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Into);
    const auto Entry = neverd_session_entry_addr(Into);
    Entries.clear();
    for (unsigned I = 0; I <= Chain; ++I) {
      Entries.push_back(Entry + I * Stride);
      State.Img.Symbols.push_back(
          neverd::Symbol::makeFunc(Entry + I * Stride, Stride));
    }
    neverd::sdk::SessionTestAccess::resetFunctions(State);
  };
  Load(Session);
  ASSERT_FALSE(takeString(neverd_prepare_call_summaries_json(Session)).empty());
  for (int64_t Cursor = 0, Steps = 0;; ++Steps) {
    ASSERT_LT(Steps, 1000);
    auto Page = llvm::json::parse(takeString(
        neverd_prefill_callees_json(Session, static_cast<int>(Cursor), 4096)));
    ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
    const auto *Object = Page->getAsObject();
    ASSERT_NE(Object, nullptr);
    EXPECT_EQ(Object->getBoolean("available"), true);
    const auto Next = Object->getInteger("next");
    if (!Next)
      break;
    Cursor = *Next;
  }
  // The prefill, not a run, prepared the bodies, each as the runs' own
  // preparation of that kept body does.
  const auto &State = *neverd::sdk::toSession(Session);
  const neverd::OmittedCalleeMemo *Memo =
      neverd::PipelineTestPeer::calleeSignatures(State.AnalysisCache);
  ASSERT_NE(Memo, nullptr);
  const auto Positions = [](const neverd::MedFunc &Function,
                            const std::set<const neverd::MedOp *> &Ops) {
    std::set<std::pair<size_t, size_t>> At;
    for (size_t B = 0; B < Function.Blocks.size(); ++B)
      for (size_t O = 0; O < Function.Blocks[B].Ops.size(); ++O)
        if (Ops.count(&Function.Blocks[B].Ops[O]))
          At.emplace(B, O);
    return At;
  };
  size_t Prepared = 0, Marked = 0;
  for (const auto &[Entry, Callee] : Memo->Callees)
    for (const auto &Conversion : Callee.Conversions) {
      if (!Conversion.Prepared)
        continue;
      SCOPED_TRACE(Entry);
      ++Prepared;
      ASSERT_TRUE(Conversion.Body);
      const auto Expected = neverd::prepareSourceStackBody(
          *Conversion.Body, State.Img, /*KeepPrologueSaves=*/false);
      const neverd::MedFunc &Got = Conversion.Prepared->Body;
      ASSERT_EQ(Got.Blocks.size(), Expected->Body.Blocks.size());
      for (size_t B = 0; B < Got.Blocks.size(); ++B) {
        const auto &GotOps = Got.Blocks[B].Ops;
        const auto &ExpectedOps = Expected->Body.Blocks[B].Ops;
        ASSERT_EQ(GotOps.size(), ExpectedOps.size());
        for (size_t O = 0; O < GotOps.size(); ++O) {
          EXPECT_EQ(GotOps[O].Opcode, ExpectedOps[O].Opcode);
          EXPECT_EQ(GotOps[O].Output.display(),
                    ExpectedOps[O].Output.display());
          EXPECT_EQ(GotOps[O].PrologueSave, ExpectedOps[O].PrologueSave);
          EXPECT_EQ(GotOps[O].ReturnAddressRead,
                    ExpectedOps[O].ReturnAddressRead);
          EXPECT_EQ(GotOps[O].SourceReturnSlotOffset,
                    ExpectedOps[O].SourceReturnSlotOffset);
          Marked += GotOps[O].PrologueSave !=
                    Conversion.Body->Blocks[B].Ops[O].PrologueSave;
        }
      }
      EXPECT_EQ(Positions(Got, Conversion.Prepared->OverwrittenSpills),
                Positions(Expected->Body, Expected->OverwrittenSpills));
      EXPECT_EQ(bool(Conversion.Prepared->ValueReads),
                bool(Expected->ValueReads));
    }
  EXPECT_GT(Prepared, 0u);
  // Preparation marked what the kept bodies leave unmarked.
  EXPECT_GT(Marked, 0u);
  std::vector<std::string> Prefilled;
  for (const neverd_va_t Entry : Entries) {
    Prefilled.push_back(takeString(neverd_decompile(Session, Entry)));
    EXPECT_FALSE(Prefilled.back().empty()) << Entry;
  }
  // A session that prepares its sources as it decompiles prints the same.
  neverd_session_t Fresh = neverd_session_create();
  const llvm::scope_exit Destroy([&] { neverd_session_destroy(Fresh); });
  Load(Fresh);
  ASSERT_FALSE(takeString(neverd_prepare_call_summaries_json(Fresh)).empty());
  for (size_t I = 0; I < Entries.size(); ++I)
    EXPECT_EQ(takeString(neverd_decompile(Fresh, Entries[I])), Prefilled[I])
        << Entries[I];
}

TEST_F(SessionCAPITest, CallSummariesAreUnavailableForAnAArch64Image) {
  std::ifstream Input(std::filesystem::path(__FILE__).parent_path() / "types" /
                          "fixtures" / "linux_libc_calls_arm64",
                      std::ios::binary);
  const std::string Path =
      write("summaries_arm64",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto Page =
      llvm::json::parse(takeString(neverd_warm_functions_json(Session, 0, 4)));
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_NE(Page->getAsObject(), nullptr);
  EXPECT_EQ(Page->getAsObject()->getBoolean("call_summaries"), false);
  auto Reply = llvm::json::parse(
      takeString(neverd_prepare_call_summaries_json(Session)));
  ASSERT_TRUE(bool(Reply)) << llvm::toString(Reply.takeError());
  ASSERT_NE(Reply->getAsObject(), nullptr);
  EXPECT_EQ(Reply->getAsObject()->getBoolean("available"), false);
  EXPECT_EQ(Reply->getAsObject()->getBoolean("ready"), false);
}

TEST_F(SessionCAPITest, WarmingPreparesTheFirstViewsOfAnAArch64Image) {
  // Warming an AArch64 image reads its functions' signature bodies as the
  // selections that call them do, and prepares what the first C views
  // read, as on x64: the function list, the widths of the image's data
  // accesses and the C emitter.  The views are those a cold session prints,
  // and every selection takes the bodies warming read.
  std::ifstream Input(std::filesystem::path(__FILE__).parent_path() / "types" /
                          "fixtures" / "linux_libc_calls_arm64",
                      std::ios::binary);
  const std::string Path = write(
      "warm_arm64", std::string(std::istreambuf_iterator<char>(Input), {}));
  std::vector<std::string> Cold;
  std::vector<neverd_va_t> Entries;
  {
    neverd_session_t Plain = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Plain, Path.c_str()), 1);
    ASSERT_GE(neverd_session_discover_functions(Plain), 0);
    for (int I = 0; I < neverd_func_count(Plain); ++I)
      Entries.push_back(neverd_func_entry(Plain, I));
    for (const neverd_va_t Entry : Entries)
      Cold.push_back(takeString(neverd_decompile(Plain, Entry)));
    neverd_session_destroy(Plain);
  }
  ASSERT_FALSE(Entries.empty());
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_FALSE(State.AccessWidths);
  auto Page = llvm::json::parse(
      takeString(neverd_warm_functions_json(Session, 0, 4096)));
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  ASSERT_NE(Page->getAsObject(), nullptr);
  EXPECT_EQ(Page->getAsObject()->getBoolean("available"), true);
  EXPECT_GT(Page->getAsObject()->getInteger("prepared").value_or(0), 0);
  EXPECT_TRUE(State.AccessWidths);
  EXPECT_TRUE(State.functionListCurrent());
  EXPECT_EQ(State.CEmitterSymbols, State.Img.Symbols.data());
  const neverd::OmittedCalleeMemo *Memo =
      neverd::PipelineTestPeer::calleeSignatures(State.AnalysisCache);
  ASSERT_NE(Memo, nullptr);
  EXPECT_FALSE(Memo->Callees.empty());
  for (size_t I = 0; I < Entries.size(); ++I) {
    SCOPED_TRACE(Entries[I]);
    EXPECT_EQ(takeString(neverd_decompile(Session, Entries[I])), Cold[I]);
  }
  // No selection converted a callee warming read again.
  for (const auto &[Entry, Callee] : Memo->Callees) {
    SCOPED_TRACE(Entry);
    EXPECT_LE(Callee.Conversions.size(), 1u);
  }
}

TEST_F(SessionCAPITest, WarmingPreparesWhatTheFirstSelectionsRead) {
  // Warming leaves the function list as a selection reads it, and the C
  // emitter prepared for the image, so the first views opened build
  // neither; the views are those a cold session prints.
  const auto Input = write("widths.elf", accessWidthCacheELF());
  std::vector<std::string> Cold;
  {
    neverd_session_t Plain = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Plain, Input.c_str()), 1);
    seedAccessWidthFunctions(Plain);
    for (const auto Entry : {DataELFEntry, DataELFEntry + 0x20})
      Cold.push_back(takeString(neverd_decompile(Plain, Entry)));
    neverd_session_destroy(Plain);
  }
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  seedAccessWidthFunctions(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_FALSE(
      takeString(neverd_warm_functions_json(Session, 0, 4096)).empty());
  EXPECT_TRUE(State.functionListCurrent());
  EXPECT_EQ(State.CEmitterSymbols, State.Img.Symbols.data());
  EXPECT_EQ(State.CEmitterSymbolCount, State.Img.Symbols.size());
  size_t Index = 0;
  for (const auto Entry : {DataELFEntry, DataELFEntry + 0x20}) {
    EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Cold[Index++]);
    EXPECT_TRUE(State.functionListCurrent());
  }
}

TEST_F(SessionCAPITest, DataAccessWidthsSurviveNavigationWithFreshSource) {
  const auto Input = write("widths.elf", accessWidthCacheELF());
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  seedAccessWidthFunctions(Session);
  auto &State = *neverd::sdk::toSession(Session);
  const auto Source = takeString(neverd_decompile(Session, DataELFEntry));
  ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
  ASSERT_TRUE(State.AccessWidths);
  ASSERT_EQ(State.AccessWidths->at(DataELFData), 8u);
  const auto *Storage = &*State.AccessWidths->begin();
  for (const auto Entry : {DataELFEntry + 0x20, DataELFEntry}) {
    ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
    EXPECT_TRUE(State.FunctionSources.empty());
    ASSERT_TRUE(State.AccessWidths);
    EXPECT_EQ(&*State.AccessWidths->begin(), Storage);
    const auto *Widths =
        neverd::sdk::SessionTestAccess::dataAccessWidths(State);
    ASSERT_NE(Widths, nullptr);
    EXPECT_EQ(&*Widths->begin(), Storage);
    const auto Fresh =
        neverd::sdk::SessionTestAccess::collectDataAccessWidths(State);
    ASSERT_TRUE(Fresh);
    EXPECT_TRUE(std::equal(Widths->begin(), Widths->end(), Fresh->begin(),
                           Fresh->end()));
  }
  EXPECT_EQ(takeString(neverd_decompile(Session, DataELFEntry)), Source);
  ASSERT_EQ(neverd_rename_addr(Session, DataELFData, "named_storage"), 0);
  const auto Renamed = takeString(neverd_decompile(Session, DataELFEntry));
  EXPECT_NE(Renamed.find("named_storage"), std::string::npos) << Renamed;
  EXPECT_NE(Renamed, Source);
}

TEST_F(SessionCAPITest, DataAccessWidthsCheckEveryExtentAndDiscardOldSource) {
  const auto Input = write("widths.elf", accessWidthCacheELF(8, 4));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  seedAccessWidthFunctions(Session);
  auto &State = *neverd::sdk::toSession(Session);
  State.Functions.resize(1);
  auto Check = [&](std::optional<unsigned> Expected) {
    State.rememberFunctionSource(DataELFEntry,
                                 neverd::sdk::Session::SourceRoute::PlainC,
                                 "old width names", nullptr);
    const auto *Widths =
        neverd::sdk::SessionTestAccess::dataAccessWidths(State);
    ASSERT_NE(Widths, nullptr);
    EXPECT_EQ(Widths->at(DataELFData), Expected);
    EXPECT_TRUE(State.FunctionSources.empty());
  };
  const auto *First = neverd::sdk::SessionTestAccess::dataAccessWidths(State);
  ASSERT_NE(First, nullptr);
  ASSERT_EQ(First->at(DataELFData), 8u);
  // Same entry count and address, different decode extent.
  State.Functions[0].Size = 2;
  Check(std::nullopt);
  // Same entry count, different address and width.
  State.Functions[0].Entry = DataELFEntry + 0x20;
  State.Functions[0].Size = 7;
  Check(4u);
  // Discovery adds a conflicting access: its data name becomes unknown.
  State.Functions.push_back({DataELFEntry, 8, "reader"});
  Check(0u);
}

TEST_F(SessionCAPITest, DataAccessWidthsSurviveDiscoveryPublication) {
  for (bool Background : {false, true}) {
    SCOPED_TRACE(Background);
    std::string Bytes = accessWidthCacheELF(8, 4);
    // The qword reader calls the dword reader immediately before returning.
    Bytes.replace(DataELFEntry - DataELFBase + 7, 6, "\xe8\x14\0\0\0\xc3",
                  6); // call entry+0x20; ret
    const auto Input = write("discovered-widths.elf", Bytes);
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Session);
    // The image states the caller's extent; the detector must find its
    // otherwise unlisted callee from the original call instruction.
    State.Img.Symbols = {neverd::Symbol::makeFunc(DataELFEntry, 13)};
    neverd::sdk::SessionTestAccess::resetFunctions(State);
    ASSERT_EQ(State.Functions.size(), 1u);
    ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
    ASSERT_EQ(State.AccessWidths->at(DataELFData), 8u);
    const auto *Storage = &*State.AccessWidths->begin();
    State.rememberFunctionSource(DataELFEntry,
                                 neverd::sdk::Session::SourceRoute::PlainC,
                                 "old width names", nullptr);
    if (Background)
      ASSERT_GE(neverd_session_discover_functions_step(Session), 0);
    ASSERT_GE(neverd_session_discover_functions(Session), 2);
    EXPECT_TRUE(State.FunctionSources.empty());
    ASSERT_TRUE(State.AccessWidths);
    EXPECT_EQ(&*State.AccessWidths->begin(), Storage);
    const auto *Updated =
        neverd::sdk::SessionTestAccess::dataAccessWidths(State);
    ASSERT_NE(Updated, nullptr);
    EXPECT_EQ(Updated->at(DataELFData), 0u);
    const auto Full =
        neverd::sdk::SessionTestAccess::collectDataAccessWidths(State);
    ASSERT_TRUE(Full);
    EXPECT_TRUE(std::equal(Updated->begin(), Updated->end(), Full->begin(),
                           Full->end()));
  }
}

TEST_F(SessionCAPITest, DataAccessWidthsRespectChangedUnsizedBoundaries) {
  for (bool SizedReader : {false, true}) {
    for (bool Jump : {false, true}) {
      SCOPED_TRACE(SizedReader);
      SCOPED_TRACE(Jump);
      std::string Code(0x60, '\xcc');
      const auto Load = [&](unsigned Offset, unsigned Width) {
        std::string Bytes = Width == 8 ? std::string("\x48\x8b\x05", 3)
                                       : std::string("\x8b\x05", 2);
        const auto Delta = static_cast<uint32_t>(
            DataELFData - (DataELFEntry + Offset + Bytes.size() + 4));
        for (unsigned I = 0; I < 4; ++I)
          Bytes += static_cast<char>(Delta >> (8 * I));
        Code.replace(Offset, Bytes.size(), Bytes);
      };
      Load(0, 8);
      Code[7] = '\xc3';
      std::fill(Code.begin() + 0x20, Code.begin() + 0x42, '\x90');
      Load(0x20, 8);
      if (Jump) {
        Code.replace(0x27, 2, "\xeb\x17"); // jmp entry+0x40
        Code[0x30] = '\xc3';
      }
      Load(0x42, 4);
      Code[0x48] = '\xc3';
      const auto Input = write("boundary-widths.elf",
                               makeDataELF(std::string(8, '\x11'), Code));
      ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
      auto &State = *neverd::sdk::toSession(Session);
      State.Functions = {{DataELFEntry, SizedReader ? 8u : 0u, "reader"},
                         {DataELFEntry + 0x20, 0, "unsized"}};
      // The jump skips another entry. The affected boundary need not be
      // adjacent to the unsized function's own entry.
      if (Jump)
        State.Functions.push_back({DataELFEntry + 0x30, 1, "skipped"});
      const auto Check = [&](std::optional<unsigned> Expected) {
        const auto *Widths =
            neverd::sdk::SessionTestAccess::dataAccessWidths(State);
        ASSERT_NE(Widths, nullptr);
        EXPECT_EQ(Widths->at(DataELFData), Expected);
        const auto Full =
            neverd::sdk::SessionTestAccess::collectDataAccessWidths(State);
        ASSERT_TRUE(Full);
        EXPECT_TRUE(std::equal(Widths->begin(), Widths->end(), Full->begin(),
                               Full->end()));
      };
      const auto Drop = [&](neverd::va_t Entry) {
        llvm::erase_if(State.Functions,
                       [=](const auto &F) { return F.Entry == Entry; });
      };
      Check(0u); // qword and dword reads disagree.
      State.Functions.push_back({DataELFEntry + 0x40, 2, "boundary"});
      Check(8u); // The new boundary hides the unsized body's dword read.
      std::reverse(State.Functions.begin(), State.Functions.end());
      Check(8u);
      Drop(DataELFEntry + 0x40);
      Check(0u);
      for (auto &F : State.Functions)
        if (F.Entry == DataELFEntry + 0x20)
          F.Size = 9;
      Check(8u); // Publishing an extent withdraws its former unsized reads.
      State.Functions.push_back({DataELFEntry + 0x40, 2, "boundary"});
      Check(8u);
      for (auto &F : State.Functions)
        if (F.Entry == DataELFEntry + 0x20)
          F.Size = 0;
      Check(8u);
      Drop(DataELFEntry);
      Check(8u); // The unsized function still states the shared qword width.
      Drop(DataELFEntry + 0x40);
      Check(0u);
      Drop(DataELFEntry + 0x20);
      Check(std::nullopt);
      State.Functions.clear();
      Check(std::nullopt);
    }
  }
}

TEST_F(SessionCAPITest, DataAccessWidthsReuseAArch64BranchAndLiteralLifts) {
  // B.cond has both a fallthrough and a forward target. Each side loads
  // a different width from the same word. The backward edge is a loop,
  // not a reason to lift that instruction a second time.
  const std::string Code("\x80\x00\x00\x54" // b.eq +16
                         "\xe0\x00\x00\x58" // ldr x0, [pc, #28]
                         "\xc0\x03\x5f\xd6" // ret
                         "\xff\xff\xff\xff" // unreachable
                         "\x81\x00\x00\x18" // ldr w1, [pc, #16]
                         "\xff\xff\xff\x17" // b -4
                         "\x1f\x20\x03\xd5"
                         "\x1f\x20\x03\xd5"
                         "\x11\x11\x11\x11\x11\x11\x11\x11",
                         40);
  const auto Path =
      write("widths-arm64.elf", makeNativeELF(true, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  const auto Entry = State.Img.Entry;
  State.Functions = {{Entry, 0, "reader"}};
  const auto Check = [&](unsigned Width) {
    const auto *Widths =
        neverd::sdk::SessionTestAccess::dataAccessWidths(State);
    ASSERT_NE(Widths, nullptr);
    EXPECT_EQ(Widths->at(Entry + 32), Width);
    const auto Full =
        neverd::sdk::SessionTestAccess::collectDataAccessWidths(State);
    ASSERT_TRUE(Full);
    EXPECT_TRUE(
        std::equal(Widths->begin(), Widths->end(), Full->begin(), Full->end()));
  };
  Check(0); // Conflicting widths.
  State.Functions[0].Size = 24;
  Check(8); // Linear decode stops before the second literal.
  State.Functions[0].Size = 12;
  Check(8);
  State.Functions.push_back({Entry + 16, 8, "second"});
  Check(0);
  State.Functions.erase(State.Functions.begin());
  State.Functions[0].Size = 0;
  Check(4);
}

TEST_F(SessionCAPITest, DataAccessWidthsUseTheMappedAArch64Words) {
  const std::string Code("\x1f\x24\x03\xd5" // bti
                         "\x20\x00\x40\xf9" // ldr x0, [x1]
                         "\x00\x42\x3b\xd5" // mrs x0, nzcv
                         "\xc0\x03\x5f\xd6" // ret
                         "\x11\x11\x11\x11\x11\x11\x11\x11",
                         24);
  const auto Path =
      write("mapped.elf", makeNativeELF(true, 0x400000, {}, Code));
  for (bool Overlap : {false, true}) {
    SCOPED_TRACE(Overlap);
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    auto &State = *neverd::sdk::toSession(Session);
    const auto Entry = State.Img.Entry;
    if (Overlap) {
      // The first segment wins at +4. Scanning the segment at the
      // entry alone would miss this literal load.
      neverd::Segment Earlier;
      Earlier.VA = Entry + 4;
      Earlier.Flags =
          neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
      Earlier.Data = {0x60, 0, 0, 0x58}; // ldr x0, [pc, #12]
      Earlier.Size = Earlier.FileSz = Earlier.Data.size();
      State.Img.Segments.insert(State.Img.Segments.begin(), std::move(Earlier));
    }
    State.Functions = {{Entry, 16, "reader"}};
    const auto *Widths =
        neverd::sdk::SessionTestAccess::dataAccessWidths(State);
    ASSERT_NE(Widths, nullptr);
    if (Overlap)
      EXPECT_EQ(Widths->at(Entry + 16), 8u);
    else
      EXPECT_EQ(Widths->at(Entry + 16), std::nullopt);
    const auto Full =
        neverd::sdk::SessionTestAccess::collectDataAccessWidths(State);
    ASSERT_TRUE(Full);
    EXPECT_TRUE(
        std::equal(Widths->begin(), Widths->end(), Full->begin(), Full->end()));
  }
}

TEST_F(SessionCAPITest, DataAccessWidthsReadOnlyTheExtentsThatChange) {
  for (const auto *Relative :
       {"Inputs/source-patch/native-processes/x64-original.exe",
        "types/fixtures/linux_libc_calls_x86",
        "types/fixtures/linux_libc_calls_x64",
        "types/fixtures/linux_libc_calls_arm",
        "types/fixtures/linux_libc_calls_arm64",
        "types/fixtures/darwin_libc_calls_x64",
        "types/fixtures/darwin_libc_calls_arm64"}) {
    SCOPED_TRACE(Relative);

    // Reading the widths again decodes only the functions whose extent
    // changed, and gives what a fresh read of every function gives, whatever
    // the list became: sizes cleared, shortened or restored, functions
    // dropped, added inside others, or listed twice with another size.
    const auto Fixture =
        std::filesystem::path(__FILE__).parent_path() / Relative;
    ASSERT_EQ(neverd_session_load(Session, Fixture.string().c_str()), 1);
    auto &State = *neverd::sdk::toSession(Session);
    ASSERT_GE(State.Functions.size(), 4u);
    const auto Original = State.Functions;
    auto Agree = [&] {
      const auto *Widths =
          neverd::sdk::SessionTestAccess::dataAccessWidths(State);
      ASSERT_NE(Widths, nullptr);
      const auto Fresh =
          neverd::sdk::SessionTestAccess::collectDataAccessWidths(State);
      ASSERT_TRUE(Fresh);
      EXPECT_TRUE(std::equal(Widths->begin(), Widths->end(), Fresh->begin(),
                             Fresh->end()));
    };
    Agree();
    // PIC fixtures can compute every memory base in preceding instructions,
    // leaving this single-instruction width inventory empty. The original
    // PE fixture also checks that the retained inventory contains accesses.
    if (State.Img.isCOFF())
      ASSERT_FALSE(State.AccessWidths->empty());
    uint64_t Seed = 0x9e3779b97f4a7c15u;
    auto Next = [&] {
      Seed ^= Seed << 13;
      Seed ^= Seed >> 7;
      Seed ^= Seed << 17;
      return Seed;
    };
    for (int Step = 0; Step < 200; ++Step) {
      SCOPED_TRACE(Step);
      auto &List = State.Functions;
      const size_t I = Next() % List.size();
      switch (Next() % 6) {
      case 0:
        List[I].Size = 0;
        break;
      case 1:
        List[I].Size = Original[Next() % Original.size()].Size;
        break;
      case 2:
        List[I].Size /= 2;
        break;
      case 3:
        if (List.size() > 2)
          List.erase(List.begin() + static_cast<std::ptrdiff_t>(I));
        break;
      case 4: {
        neverd::sdk::FuncInfo Inside = List[I];
        Inside.Entry += 1 + Next() % 8;
        Inside.Size = Next() % 2 ? 0 : 16;
        List.push_back(Inside);
        break;
      }
      default: {
        neverd::sdk::FuncInfo Twice = List[I];
        Twice.Size += 1 + Next() % 32;
        List.push_back(Twice);
        break;
      }
      }
      Agree();
    }
    State.Functions = Original;
    Agree();
  }
}

TEST_F(SessionCAPITest, DataAccessWidthsSurviveUnchangedTargetOptions) {
  const auto Input = write("defaults.elf", accessWidthCacheELF());
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  seedAccessWidthFunctions(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
  const auto Revision = State.FunctionListRevision;

  ASSERT_EQ(neverd_evm_set_hardfork(Session, "not-a-fork"), 0);
  EXPECT_FALSE(takeString(neverd_last_error(Session)).empty());
  ASSERT_EQ(neverd_evm_set_hardfork(Session, "latest"), 1);
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
  neverd_evm_set_strict(Session, 2);
  neverd_sbf_set_strict(Session, 1);
  ASSERT_EQ(neverd_sbf_set_version(Session, "auto"), 1);
  ASSERT_EQ(neverd_sbf_set_cluster(Session, "mainnet-beta"), 1);
  neverd_sbf_set_slot(Session, neverd::sbf::kCurrentSlot);
  ASSERT_EQ(neverd_sbf_set_loader(Session, "loader-v3"), 1);
  ASSERT_EQ(neverd_sbf_set_purpose(Session, "execution"), 1);
  EXPECT_EQ(State.FunctionListRevision, Revision);
  ASSERT_TRUE(State.AccessWidths);
  EXPECT_EQ(State.AccessWidths->at(DataELFData), 8u);

  neverd_sbf_set_slot(Session, 42);
  EXPECT_FALSE(State.AccessWidths);
  ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
  neverd_sbf_set_slot(Session, 42);
  EXPECT_TRUE(State.AccessWidths);
}

TEST_F(SessionCAPITest, DataAccessWidthsRetireOnEditsPolicyAndSignatures) {
  const auto Input = write("widths.elf", accessWidthCacheELF());
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  seedAccessWidthFunctions(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
  auto Rebuild = [&] {
    EXPECT_FALSE(State.AccessWidths);
    EXPECT_TRUE(State.AccessWidthsFunctions.empty());
    ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
    EXPECT_EQ(State.AccessWidths->at(DataELFData), 8u);
  };
  ASSERT_EQ(neverd_func_create(Session, DataELFEntry + 0x10), 0);
  Rebuild();
  ASSERT_EQ(neverd_func_delete(Session, DataELFEntry + 0x10), 0);
  Rebuild();
  neverd_evm_set_strict(Session, 0);
  Rebuild();
  const auto Empty = Directory / "empty-signatures";
  std::filesystem::create_directory(Empty);
  ASSERT_GE(neverd_auto_apply_signatures(Session, Empty.string().c_str()), 0);
  Rebuild();
  ASSERT_EQ(neverd_prepare_function(Session, DataELFEntry), 1);
  ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
  neverd::sdk::SessionTestAccess::selectFunction(State, DataELFEntry + 0x20);
  ASSERT_TRUE(State.AccessWidths);
  neverd::sdk::SessionTestAccess::clearFeatures(State);
  ASSERT_EQ(neverd_prepare_function(Session, DataELFEntry + 0x20), 1);
  Rebuild();
}

TEST_F(SessionCAPITest, DataAccessWidthsRetireOnSameAddressImageReplacement) {
  const auto Wide = write("wide.elf", accessWidthCacheELF());
  const auto Narrow = write("narrow.elf", accessWidthCacheELF(4, 4));
  ASSERT_EQ(neverd_session_load(Session, Wide.c_str()), 1);
  seedAccessWidthFunctions(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
  ASSERT_EQ(State.AccessWidths->at(DataELFData), 8u);
  const auto Missing = (Directory / "missing.elf").string();
  ASSERT_EQ(neverd_session_load(Session, Missing.c_str()), 0);
  ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
  EXPECT_EQ(State.AccessWidths->at(DataELFData), 8u);
  ASSERT_EQ(neverd_session_load(Session, Narrow.c_str()), 1);
  EXPECT_FALSE(State.AccessWidths);
  seedAccessWidthFunctions(Session);
  ASSERT_NE(neverd::sdk::SessionTestAccess::dataAccessWidths(State), nullptr);
  EXPECT_EQ(State.AccessWidths->at(DataELFData), 4u);
}

// A universal Mach-O file of \p Slices, each at a page boundary.
std::string makeFatMachO(const std::vector<std::string> &Slices) {
  using namespace llvm::MachO;
  constexpr uint32_t Alignment = 12;
  std::string Bytes(sizeof(fat_header) + Slices.size() * sizeof(fat_arch),
                    '\0');
  const auto put32 = [&](size_t Offset, uint32_t Value) {
    llvm::support::endian::write32be(Bytes.data() + Offset, Value);
  };
  put32(0, FAT_MAGIC);
  put32(4, static_cast<uint32_t>(Slices.size()));
  for (size_t I = 0; I < Slices.size(); ++I) {
    Bytes.resize(llvm::alignTo(Bytes.size(), uint64_t(1) << Alignment), '\0');
    const auto &Slice = Slices[I];
    const auto *Header = reinterpret_cast<const mach_header_64 *>(Slice.data());
    const size_t Entry = sizeof(fat_header) + I * sizeof(fat_arch);
    put32(Entry, Header->cputype);
    put32(Entry + 4, Header->cpusubtype);
    put32(Entry + 8, static_cast<uint32_t>(Bytes.size()));
    put32(Entry + 12, static_cast<uint32_t>(Slice.size()));
    put32(Entry + 16, Alignment);
    Bytes += Slice;
  }
  return Bytes;
}

TEST_F(SessionCAPITest, IdentifyListsWhatLoadingReads) {
  const auto rows = [](const std::string &Path) {
    auto Parsed =
        llvm::json::parse(takeString(neverd_identify_json(Path.c_str())));
    std::vector<llvm::json::Object> Result;
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      return Result;
    }
    if (const auto *Rows = Parsed->getAsObject()->getArray("rows"))
      for (const auto &Row : *Rows)
        Result.push_back(*Row.getAsObject());
    return Result;
  };
  const auto text = [](const llvm::json::Object &Row) {
    return Row.getString("text").value_or("").str();
  };
  const auto loadable = [](const llvm::json::Object &Row) {
    return Row.getBoolean("loadable").value_or(false);
  };
  // An ELF executable has its row, and any file is a binary file last.
  const std::string Native = makeNativeELF(false);
  const auto NativePath = write("identify.elf", Native);
  auto Rows = rows(NativePath);
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(text(Rows[0]), "ELF64 for x86-64 (Executable)");
  EXPECT_EQ(Rows[0].getString("loader").value_or(""), "elf");
  EXPECT_EQ(Rows[0].getString("processor").value_or(""), "x86_64");
  EXPECT_TRUE(loadable(Rows[0]));
  EXPECT_EQ(text(Rows[1]), "Binary file");
  EXPECT_EQ(Rows[1].getString("loader").value_or(""), "binary");
  EXPECT_TRUE(loadable(Rows[1]));
  ASSERT_EQ(neverd_session_load(Session, NativePath.c_str()), 1);
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "x86_64");
  // An inconsistent MIPS ISA profile and a big-endian x86 ELF are named and
  // refused, as loading refuses them.
  std::string Mips = Native;
  llvm::support::endian::write16le(Mips.data() + llvm::ELF::EI_NIDENT + 2,
                                   llvm::ELF::EM_MIPS);
  // Explicitly mismatch a 32-bit ISA with ELF64. Zero flags select a
  // historical ISA and are rejected by a different profile check.
  llvm::support::endian::write32le(
      Mips.data() + offsetof(llvm::object::ELF64LE::Ehdr, e_flags),
      llvm::ELF::EF_MIPS_ARCH_32R2);
  const auto MipsPath = write("identify-mips.elf", Mips);
  Rows = rows(MipsPath);
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(text(Rows[0]), "ELF64 for MIPS (Executable)");
  EXPECT_FALSE(loadable(Rows[0]));
  const auto Reason = Rows[0].getString("reason").value_or("");
  EXPECT_TRUE(Reason.starts_with("elf: MIPS requires matching ELF"))
      << Reason.str();
  EXPECT_EQ(neverd_session_load(Session, MipsPath.c_str()), 0);
  const std::string LoadError = takeString(neverd_last_error(Session));
  EXPECT_EQ(llvm::StringRef(LoadError).rtrim(), Reason);
  std::string Big = Native;
  Big[llvm::ELF::EI_DATA] = llvm::ELF::ELFDATA2MSB;
  Rows = rows(write("identify-big.elf", Big));
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_FALSE(loadable(Rows[0]));
  // A thin Mach-O file, and a universal one with a row per slice: every
  // slice that reads is loadable, and the one loading reads by default,
  // the host's own, is preferred.
  Rows = rows(write("identify.macho", makeObservedMachO(true, "_start")));
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(text(Rows[0]), "Mach-O file (EXECUTE). ARM64");
  EXPECT_TRUE(loadable(Rows[0]));
  const auto FatPath =
      write("identify-fat", makeFatMachO({makeObservedMachO(false, "_start"),
                                          makeObservedMachO(true, "_start")}));
  Rows = rows(FatPath);
  ASSERT_EQ(Rows.size(), 3u);
  EXPECT_EQ(text(Rows[0]), "Fat Mach-O file, 1. X86_64");
  EXPECT_EQ(text(Rows[1]), "Fat Mach-O file, 2. ARM64");
  EXPECT_TRUE(loadable(Rows[0]));
  EXPECT_TRUE(loadable(Rows[1]));
  ASSERT_NE(Rows[0].getBoolean("preferred").value_or(false),
            Rows[1].getBoolean("preferred").value_or(false));
  const auto &Chosen =
      Rows[0].getBoolean("preferred").value_or(false) ? Rows[0] : Rows[1];
  ASSERT_EQ(neverd_session_load(Session, FatPath.c_str()), 1);
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)),
            Chosen.getString("processor").value_or(""));
  // Bytecode text is EVM by its contents; other contents named as bytecode
  // are EVM for the name alone, which a dialog does not choose by default.
  Rows = rows(write("identify-contract.evm", "6001600055"));
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(text(Rows[0]), "EVM bytecode");
  EXPECT_TRUE(loadable(Rows[0]));
  EXPECT_FALSE(Rows[0].getBoolean("by_name").value_or(true));
  Rows = rows(write("identify-firmware.bin", std::string(64, '\x07')));
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(text(Rows[0]), "EVM bytecode");
  EXPECT_TRUE(Rows[0].getBoolean("by_name").value_or(false));
  // Data no loader reads is a binary file only.
  Rows = rows(write("identify.dat", std::string(64, '\x07')));
  ASSERT_EQ(Rows.size(), 1u);
  EXPECT_EQ(text(Rows[0]), "Binary file");
}

// A universal Mach-O file is read as the slice the load options name, by
// the architecture its header gives, and the options keep that slice. A
// slice the file does not have, and a file that is no universal one, are
// refused with it.
TEST_F(SessionCAPITest, LoadsTheUniversalSliceTheOptionsName) {
  const auto FatPath =
      write("slice-fat", makeFatMachO({makeObservedMachO(false, "_start"),
                                       makeObservedMachO(true, "_start")}));
  ASSERT_EQ(
      neverd_session_set_load_options(Session, R"({"macho_slice":"x86_64"})"),
      0);
  ASSERT_EQ(neverd_session_load(Session, FatPath.c_str()), 1);
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "x86_64");
  ASSERT_EQ(
      neverd_session_set_load_options(Session, R"({"macho_slice":"arm64"})"),
      0);
  ASSERT_EQ(neverd_session_load(Session, FatPath.c_str()), 1);
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "aarch64");
  EXPECT_EQ(takeString(neverd_session_load_options_json(Session)),
            R"({"loader":"auto","macho_slice":"arm64"})");
  ASSERT_EQ(
      neverd_session_set_load_options(Session, R"({"macho_slice":"ppc"})"), 0);
  EXPECT_EQ(neverd_session_load(Session, FatPath.c_str()), 0);
  EXPECT_NE(takeString(neverd_last_error(Session))
                .find("no slice for ppc that reads; its slices are x86_64, "
                      "arm64"),
            std::string::npos);
  ASSERT_EQ(
      neverd_session_set_load_options(Session, R"({"macho_slice":"arm64"})"),
      0);
  const auto ThinPath = write("slice-thin", makeObservedMachO(true, "_start"));
  EXPECT_EQ(neverd_session_load(Session, ThinPath.c_str()), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("not a universal one"),
            std::string::npos);
  const auto ELFPath = write("slice.elf", makeNativeELF(false));
  EXPECT_EQ(neverd_session_load(Session, ELFPath.c_str()), 0);
  EXPECT_NE(
      takeString(neverd_last_error(Session)).find("no universal Mach-O file"),
      std::string::npos);
  // Only a file's own loader reads a slice of it.
  EXPECT_EQ(neverd_session_set_load_options(
                Session, R"({"loader":"binary","macho_slice":"arm64"})"),
            -1);
  EXPECT_EQ(neverd_session_set_load_options(Session, R"({"macho_slice":""})"),
            -1);
}

TEST_F(SessionCAPITest, AnotherSliceReadsAndKeepsWhatIsItsOwn) {
  // Slices whose function is named apart: the one read by default here, and
  // the other, whose names, project files and patches are its own.
  const auto FatPath =
      write("apart-fat", makeFatMachO({makeObservedMachO(false, "_left"),
                                       makeObservedMachO(true, "_right")}));
  constexpr neverd_va_t Entry = 0x100000400;
  // Where the slices lie in the file: each at a 4 KiB boundary.
  constexpr uint64_t Offsets[] = {0x1000, 0x3000};
  // The listing names each slice as load options name it.
  auto Listed =
      llvm::json::parse(takeString(neverd_identify_json(FatPath.c_str())));
  ASSERT_TRUE(bool(Listed));
  std::vector<std::string> Slices;
  for (const auto &Row : *Listed->getAsObject()->getArray("rows"))
    if (const auto Slice = Row.getAsObject()->getString("macho_slice"))
      Slices.push_back(Slice->str());
  EXPECT_EQ(Slices, (std::vector<std::string>{"x86_64", "arm64"}));
  ASSERT_EQ(neverd_session_load(Session, FatPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const bool DefaultIsX86 =
      takeString(neverd_session_arch_name(Session)) == "x86_64";
  const std::string Other = DefaultIsX86 ? "arm64" : "x86_64";
  const uint64_t OtherOffset = Offsets[DefaultIsX86 ? 1 : 0];
  const auto Named = [&](const char *Name) {
    for (int I = 0; I < neverd_func_count(Session); ++I)
      if (takeString(neverd_func_name(Session, I)) == Name)
        return true;
    return false;
  };
  const auto Project = [&] {
    auto Parsed = llvm::json::parse(takeString(neverd_project_json(Session)));
    EXPECT_TRUE(bool(Parsed));
    return Parsed ? *Parsed->getAsObject() : llvm::json::Object();
  };
  EXPECT_TRUE(Named(DefaultIsX86 ? "_left" : "_right"));
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  neverd_annotation_set(Session, Entry, "the default slice");
  ASSERT_EQ(neverd_annotations_save(Session), 0)
      << takeString(neverd_last_error(Session));
  const auto DefaultProject = Project();
  // The slice of the default load is the file's, as before slices were
  // named: its project folder is the file's own.
  EXPECT_EQ(DefaultProject.getString("folder")->str(), FatPath + ".neverd");
  const std::string OtherOptions = R"({"macho_slice":")" + Other + R"("})";
  ASSERT_EQ(neverd_session_set_load_options(Session, OtherOptions.c_str()), 0);
  ASSERT_EQ(neverd_session_load(Session, FatPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(Named(DefaultIsX86 ? "_right" : "_left"));
  EXPECT_FALSE(Named(DefaultIsX86 ? "_left" : "_right"));
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  EXPECT_TRUE(takeString(neverd_annotation_get(Session, Entry)).empty());
  neverd_annotation_set(Session, Entry, "the other slice");
  ASSERT_EQ(neverd_annotations_save(Session), 0)
      << takeString(neverd_last_error(Session));
  const auto OtherProject = Project();
  EXPECT_NE(OtherProject.getString("folder"),
            DefaultProject.getString("folder"));
  EXPECT_EQ(OtherProject.getBoolean("matches"), true);
  EXPECT_EQ(OtherProject.getObject("input")->getString("macho_slice"), Other);
  // A patch is made in the slice that was read.
  neverd_byte_patch_options_v1 Patch{};
  Patch.struct_size = sizeof(Patch);
  Patch.address = Entry + 1;
  Patch.kind = "bytes";
  Patch.bytes = "09";
  ASSERT_FALSE(takeString(neverd_byte_patch_apply(Session, &Patch)).empty())
      << takeString(neverd_last_error(Session));
  const auto *Patches = neverd_byte_patches_snapshot_v1(Session);
  ASSERT_TRUE(Patches);
  ASSERT_EQ(Patches->row_count, 1u);
  EXPECT_EQ(Patches->rows[0].file_offset, OtherOffset + 0x401);
  neverd_byte_patch_snapshot_free_v1(Patches);
  // Saved, the slice is read again by the next load that names none.
  ASSERT_EQ(neverd_load_options_save(Session), 0)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_byte_patch_revert(Session, Entry + 1, 1), 0)
      << takeString(neverd_last_error(Session));
  neverd_session_destroy(Session);
  Session = neverd_session_create();
  ASSERT_TRUE(Session);
  neverd_session_set_debug_info_enabled(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, FatPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(Named(DefaultIsX86 ? "_right" : "_left"));
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  EXPECT_EQ(takeString(neverd_annotation_get(Session, Entry)),
            "the other slice");
  // The default slice keeps what was made of it.
  const std::string DefaultOptions = std::string(R"({"macho_slice":")") +
                                     (DefaultIsX86 ? "x86_64" : "arm64") +
                                     R"("})";
  ASSERT_EQ(neverd_session_set_load_options(Session, DefaultOptions.c_str()),
            0);
  ASSERT_EQ(neverd_session_load(Session, FatPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  EXPECT_EQ(takeString(neverd_annotation_get(Session, Entry)),
            "the default slice");
  EXPECT_EQ(Project().getString("folder"), DefaultProject.getString("folder"));
}

// A static library is read as the member the load options name, by its
// name or position, or as its only object when they name none; each member
// keeps its own names, project files and patches, which land in the
// member's bytes in the library.
TEST_F(SessionCAPITest, AMemberOfAStaticLibraryReadsAndKeepsWhatIsItsOwn) {
  const std::string Left = makeObservedMachO(false, "_left");
  const std::string Right = makeObservedMachO(false, "_right");
  std::vector<llvm::NewArchiveMember> Members;
  for (const auto &[Name, Bytes] :
       {std::pair{"left.o", &Left}, std::pair{"right.o", &Right}}) {
    llvm::NewArchiveMember Member;
    Member.Buf = llvm::MemoryBuffer::getMemBufferCopy(*Bytes, Name);
    Member.MemberName = Name;
    Members.push_back(std::move(Member));
  }
  auto Archive = llvm::writeArchiveToBuffer(
      Members, llvm::SymtabWritingMode::NoSymtab, llvm::object::Archive::K_GNU,
      /*Deterministic=*/true, /*Thin=*/false);
  ASSERT_TRUE(bool(Archive)) << llvm::toString(Archive.takeError());
  const std::string Bytes = (*Archive)->getBuffer().str();
  const auto LibraryPath = write("members.a", Bytes);
  constexpr neverd_va_t Entry = 0x100000400;
  const auto Named = [&](const char *Name) {
    for (int I = 0; I < neverd_func_count(Session); ++I)
      if (takeString(neverd_func_name(Session, I)) == Name)
        return true;
    return false;
  };
  const auto Project = [&] {
    auto Parsed = llvm::json::parse(takeString(neverd_project_json(Session)));
    EXPECT_TRUE(bool(Parsed));
    return Parsed ? *Parsed->getAsObject() : llvm::json::Object();
  };
  // The listing names each member as load options name it.
  auto Listed =
      llvm::json::parse(takeString(neverd_identify_json(LibraryPath.c_str())));
  ASSERT_TRUE(bool(Listed));
  std::vector<std::string> Listing;
  for (const auto &Row : *Listed->getAsObject()->getArray("rows"))
    if (const auto Member = Row.getAsObject()->getString("archive_member")) {
      Listing.push_back(Member->str());
      EXPECT_TRUE(Row.getAsObject()->getBoolean("loadable").value_or(false));
    }
  EXPECT_EQ(Listing, (std::vector<std::string>{"left.o", "right.o"}));
  // With two objects, a load that names none reads none.
  EXPECT_EQ(neverd_session_load(Session, LibraryPath.c_str()), 0);
  EXPECT_NE(takeString(neverd_last_error(Session))
                .find("holds 2 object files (left.o, right.o)"),
            std::string::npos);
  ASSERT_EQ(neverd_session_set_load_options(Session,
                                            R"({"archive_member":"left.o"})"),
            0);
  ASSERT_EQ(neverd_session_load(Session, LibraryPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(Named("_left"));
  EXPECT_FALSE(Named("_right"));
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  neverd_annotation_set(Session, Entry, "the left member");
  ASSERT_EQ(neverd_annotations_save(Session), 0)
      << takeString(neverd_last_error(Session));
  const auto LeftProject = Project();
  EXPECT_NE(LeftProject.getString("folder")->str(), LibraryPath + ".neverd");
  EXPECT_EQ(LeftProject.getObject("input")->getString("archive_member"),
            "left.o");
  // By its position, the other member; nothing of the first is its own.
  ASSERT_EQ(neverd_session_set_load_options(Session, R"({"archive_member":1})"),
            0);
  ASSERT_EQ(neverd_session_load(Session, LibraryPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(Named("_right"));
  EXPECT_FALSE(Named("_left"));
  // Loaded by its position, the member is kept by its name.
  EXPECT_EQ(takeString(neverd_session_load_options_json(Session)),
            R"({"archive_member":"right.o","loader":"auto"})");
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  EXPECT_TRUE(takeString(neverd_annotation_get(Session, Entry)).empty());
  const auto RightProject = Project();
  EXPECT_NE(RightProject.getString("folder"), LeftProject.getString("folder"));
  EXPECT_EQ(RightProject.getBoolean("matches"), true);
  // A patch is made in the member that was read, where the library holds
  // its bytes.
  const size_t RightOffset = Bytes.find(Right);
  ASSERT_NE(RightOffset, std::string::npos);
  neverd_byte_patch_options_v1 Patch{};
  Patch.struct_size = sizeof(Patch);
  Patch.address = Entry + 1;
  Patch.kind = "bytes";
  Patch.bytes = "09";
  ASSERT_FALSE(takeString(neverd_byte_patch_apply(Session, &Patch)).empty())
      << takeString(neverd_last_error(Session));
  const auto *Patches = neverd_byte_patches_snapshot_v1(Session);
  ASSERT_TRUE(Patches);
  ASSERT_EQ(Patches->row_count, 1u);
  EXPECT_EQ(Patches->rows[0].file_offset, RightOffset + 0x401);
  neverd_byte_patch_snapshot_free_v1(Patches);
  // Written out, the library is the same but for the member's patched byte.
  const std::string Patched = LibraryPath + ".patched";
  ASSERT_EQ(neverd_byte_patches_export(Session, Patched.c_str(), 0), 0)
      << takeString(neverd_last_error(Session));
  std::ifstream Written(Patched, std::ios::binary);
  const std::string Out((std::istreambuf_iterator<char>(Written)),
                        std::istreambuf_iterator<char>());
  std::string Expected = Bytes;
  Expected[RightOffset + 0x401] = '\x09';
  EXPECT_TRUE(Out == Expected);
  ASSERT_EQ(neverd_byte_patch_revert(Session, Entry + 1, 1), 0)
      << takeString(neverd_last_error(Session));
  // Saved, the member is read again by the next load that names none.
  ASSERT_EQ(neverd_load_options_save(Session), 0)
      << takeString(neverd_last_error(Session));
  neverd_session_destroy(Session);
  Session = neverd_session_create();
  ASSERT_TRUE(Session);
  neverd_session_set_debug_info_enabled(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, LibraryPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(Named("_right"));
  // The first member keeps what was made of it.
  ASSERT_EQ(neverd_session_set_load_options(Session,
                                            R"({"archive_member":"left.o"})"),
            0);
  ASSERT_EQ(neverd_session_load(Session, LibraryPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  EXPECT_EQ(takeString(neverd_annotation_get(Session, Entry)),
            "the left member");
  EXPECT_EQ(Project().getString("folder"), LeftProject.getString("folder"));
  // A member is read by its file's own loader, and named by a name, an id
  // or a position.
  for (const char *Invalid :
       {R"({"loader":"binary","archive_member":"left.o"})",
        R"({"archive_member":""})", R"({"archive_member":-1})",
        R"({"archive_member":"left.o","macho_slice":"x86_64"})"})
    EXPECT_EQ(neverd_session_set_load_options(Session, Invalid), -1) << Invalid;
  const auto ELFPath = write("member.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_set_load_options(Session,
                                            R"({"archive_member":"left.o"})"),
            0);
  EXPECT_EQ(neverd_session_load(Session, ELFPath.c_str()), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("no static library"),
            std::string::npos);
}

TEST_F(SessionCAPITest, BinaryFilesReadTheirProcessorFromTheirBytes) {
  // This program's own code, cut from its ELF file: bytes no header
  // describes, which still name the processor they were built for.
#if defined(__x86_64__) || defined(_M_X64)
  const std::string Host = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
  const std::string Host = "aarch64";
#else
  const std::string Host;
#endif
  static int Anchor;
  const std::string Self = llvm::sys::fs::getMainExecutable(nullptr, &Anchor);
  std::ifstream Input(Self, std::ios::binary);
  const std::string Image((std::istreambuf_iterator<char>(Input)),
                          std::istreambuf_iterator<char>());
  using Ehdr = llvm::object::ELF64LE::Ehdr;
  using Shdr = llvm::object::ELF64LE::Shdr;
  if (Host.empty() || Image.size() < sizeof(Ehdr) ||
      Image.compare(0, 4, llvm::ELF::ElfMagic) != 0 ||
      Image[llvm::ELF::EI_CLASS] != llvm::ELF::ELFCLASS64 ||
      Image[llvm::ELF::EI_DATA] != llvm::ELF::ELFDATA2LSB)
    GTEST_SKIP() << "the test reads code from a little-endian ELF64 host";
  const auto *Header = reinterpret_cast<const Ehdr *>(Image.data());
  const auto *Sections =
      reinterpret_cast<const Shdr *>(Image.data() + Header->e_shoff);
  const Shdr &Names = Sections[Header->e_shstrndx];
  std::string Code;
  for (unsigned I = 0; I < Header->e_shnum; ++I)
    if (llvm::StringRef(Image.data() + Names.sh_offset + Sections[I].sh_name) ==
        ".text")
      Code = Image.substr(Sections[I].sh_offset,
                          std::min<uint64_t>(Sections[I].sh_size, 1 << 18));
  ASSERT_GE(Code.size(), 1u << 16);
  const auto Path = write("dump.bin", Code);

  auto Reply =
      llvm::json::parse(takeString(neverd_identify_json(Path.c_str())));
  ASSERT_TRUE(static_cast<bool>(Reply));
  const auto *Rows = Reply->getAsObject()->getArray("rows");
  ASSERT_TRUE(Rows && !Rows->empty());
  const auto &Binary = *Rows->back().getAsObject();
  EXPECT_EQ(Binary.getString("status"), "settled");
  EXPECT_EQ(Binary.getString("detected"), Host);
  EXPECT_EQ(Binary.getInteger("code_offset"), 0);

  // Opened as a binary file with no processor named, it reads as that one,
  // and the load says what decided it.
  ASSERT_EQ(neverd_session_set_load_options(Session, R"({"loader":"binary"})"),
            0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), Host);
  auto Load =
      llvm::json::parse(takeString(neverd_session_load_options_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Load));
  EXPECT_EQ(Load->getAsObject()->getString("processor"), Host);
  EXPECT_EQ(Load->getAsObject()->getString("processor_source"), "detected");
  EXPECT_NE(Load->getAsObject()
                ->getString("processor_evidence")
                .value_or("")
                .find("of the code"),
            llvm::StringRef::npos);

  // Bytes that look like no code are refused, and say so.
  const auto Zeros = write("zeros.bin", std::string(1 << 16, '\0'));
  ASSERT_EQ(neverd_session_set_load_options(Session, R"({"loader":"binary"})"),
            0);
  EXPECT_EQ(neverd_session_load(Session, Zeros.c_str()), 0);
  EXPECT_NE(takeString(neverd_last_error(Session))
                .find("no part of the file looks like code"),
            std::string::npos);
}

TEST_F(SessionCAPITest, M68KProcessorChoiceSurvivesReopeningTheSameBytes) {
  const std::string Bytes("\x4e\x74\0\4\x49\xc0\x4e\x75", 8);
  const auto Path = write("later-cores.bin", Bytes);
  for (const auto *Name : {"m68010", "m68020", "m68010"}) {
    SCOPED_TRACE(Name);
    const std::string Options =
        std::string(R"({"loader":"binary","processor":")") + Name +
        R"(","base":"400000"})";
    ASSERT_EQ(neverd_session_set_load_options(Session, Options.c_str()), 0);
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
        << takeString(neverd_last_error(Session));
    const auto Saved = takeString(neverd_session_load_options_json(Session));
    auto Load = llvm::json::parse(Saved);
    ASSERT_TRUE(bool(Load) && Load->getAsObject());
    EXPECT_EQ(Load->getAsObject()->getString("processor").value_or(""), Name);
    ASSERT_EQ(neverd_session_set_load_options(Session, Saved.c_str()), 0);
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
        << takeString(neverd_last_error(Session));
    const bool Is020 = llvm::StringRef(Name) == "m68020";
    const auto Text =
        takeString(neverd_disasm_json(Session, Is020 ? 0x400004 : 0x400000, 1));
    auto Parsed = llvm::json::parse(Text);
    ASSERT_TRUE(bool(Parsed)) << Text;
    const auto *Rows = Parsed->getAsArray();
    ASSERT_TRUE(Rows && Rows->size() == 1) << Text;
    const auto *Row = (*Rows)[0].getAsObject();
    ASSERT_TRUE(Row);
    EXPECT_EQ(Row->getString("mnemonic").value_or(""),
              Is020 ? "extb.l" : "rtd");
  }
}

TEST_F(SessionCAPITest, M68KVectorsAndAdditionalEntriesSurviveReopening) {
  for (
      const auto *Invalid :
      {R"({"vectors":true})",
       R"({"loader":"binary","processor":"x86","vectors":true})",
       R"({"loader":"binary","processor":"m68k","platform":"windows"})",
       R"({"loader":"binary","processor":"m68k","vectors":"true"})",
       R"({"loader":"binary","processor":"m68k","additional_entries":3})",
       R"({"loader":"binary","processor":"m68k","additional_entries":[-1]})",
       R"({"loader":"binary","processor":"m68k","additional_entries":["oops"]})"})
    EXPECT_EQ(neverd_session_set_load_options(Session, Invalid), -1) << Invalid;
  std::string Bytes(0x106, '\0');
  llvm::support::endian::write32be(Bytes.data(), 0xfffe00);
  llvm::support::endian::write32be(Bytes.data() + 4, 0x400100);
  for (auto At : {0x100, 0x102, 0x104})
    llvm::support::endian::write16be(Bytes.data() + At, 0x4e75);
  const auto Path = write("vectors.bin", Bytes);
  const char *Options = R"({"loader":"binary","processor":"m68k",)"
                        R"("base":"400000","vectors":true,)"
                        R"("additional_entries":[4194562,"0x400104"]})";
  ASSERT_EQ(neverd_session_set_load_options(Session, Options), 0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(neverd_session_entry_addr(Session), 0x400100u);
  const auto Saved = takeString(neverd_session_load_options_json(Session));
  auto Load = llvm::json::parse(Saved);
  ASSERT_TRUE(bool(Load));
  const auto *Mapping = Load->getAsObject();
  ASSERT_TRUE(Mapping);
  EXPECT_EQ(Mapping->getBoolean("vectors"), true);
  EXPECT_EQ(Mapping->getString("platform"), "auto");
  ASSERT_TRUE(Mapping->getArray("additional_entries"));
  ASSERT_EQ(Mapping->getArray("additional_entries")->size(), 2u);
  ASSERT_EQ(neverd_session_set_load_options(Session, Saved.c_str()), 0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_load_options_json(Session)), Saved);
  ASSERT_EQ(neverd_session_set_load_options(
                Session, R"({"loader":"binary","processor":"m68k",)"
                         R"("base":"400000","vectors":true,"platform":"sysv",)"
                         R"("entry":"0x400104"})"),
            0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(neverd_session_entry_addr(Session), 0x400104u);
  auto Chosen =
      llvm::json::parse(takeString(neverd_session_load_options_json(Session)));
  ASSERT_TRUE(bool(Chosen));
  EXPECT_EQ(Chosen->getAsObject()->getString("platform"), "sysv");
  EXPECT_EQ(Chosen->getAsObject()->getString("platform_source"), "user");
}

TEST_F(SessionCAPITest, BinaryFilesLoadAsAskedAndDecompile) {
  // nop; nop; mov eax, 7; ret: x86-64 code no header describes, named as EVM
  // bytecode often is.
  const std::string Code("\x90\x90\xb8\x07\x00\x00\x00\xc3", 8);
  const auto Path = write("firmware.bin", Code);
  ASSERT_EQ(neverd_session_set_load_options(
                Session, R"({"loader":"binary","processor":"x86_64",)"
                         R"("base":"0x400000","entry":"0x400002"})"),
            0)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "x86_64");
  EXPECT_EQ(neverd_session_entry_addr(Session), 0x400002u);
  EXPECT_NE(takeString(neverd_disasm_json(Session, 0x400002, 1)).find("mov"),
            std::string::npos);
  // Three instructions show no platform: System V is assumed, and says so.
  auto Load =
      llvm::json::parse(takeString(neverd_session_load_options_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Load));
  EXPECT_EQ(Load->getAsObject()->getString("platform"), "sysv");
  EXPECT_EQ(Load->getAsObject()->getString("platform_source"), "detected");
  EXPECT_NE(Load->getAsObject()
                ->getString("platform_evidence")
                .value_or("")
                .find("assumed"),
            llvm::StringRef::npos);
  EXPECT_NE(takeString(neverd_decompile(Session, 0x400002)).find("7"),
            std::string::npos)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(neverd_session_analyze(Session), 1);
  // Kept with the input, the choice reads the file the same way unasked.
  // "auto" refuses it: only its .bin name ties it to EVM bytecode, which
  // the user reads it as by choosing that loader.
  ASSERT_EQ(neverd_load_options_save(Session), 0)
      << takeString(neverd_last_error(Session));
  {
    neverd_session_t Again = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Again, Path.c_str()), 1);
    EXPECT_EQ(takeString(neverd_session_arch_name(Again)), "x86_64");
    EXPECT_NE(
        takeString(neverd_session_load_options_json(Again)).find("binary"),
        std::string::npos);
    ASSERT_EQ(neverd_session_set_load_options(Again, R"({"loader":"auto"})"),
              0);
    EXPECT_EQ(neverd_session_load(Again, Path.c_str()), 0);
    EXPECT_NE(takeString(neverd_last_error(Again)).find("choose its loader"),
              std::string::npos);
    ASSERT_EQ(neverd_session_set_load_options(Again, R"({"loader":"evm"})"), 0);
    ASSERT_EQ(neverd_session_load(Again, Path.c_str()), 1);
    EXPECT_EQ(takeString(neverd_session_arch_name(Again)), "evm");
    EXPECT_EQ(takeString(neverd_session_load_options_json(Again)),
              R"({"loader":"evm"})");
    neverd_session_destroy(Again);
  }
  // Options the loader cannot follow are refused.
  EXPECT_EQ(neverd_session_set_load_options(
                Session, R"({"loader":"binary","processor":"mips"})"),
            -1);
  ASSERT_EQ(
      neverd_session_set_load_options(
          Session, R"({"loader":"binary","processor":"x86","size":"0x100"})"),
      0);
  EXPECT_EQ(neverd_session_load(Session, Path.c_str()), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("end of the file"),
            std::string::npos);
  // A 32-bit processor addresses no byte past 4 GiB.
  ASSERT_EQ(neverd_session_set_load_options(
                Session, R"({"loader":"binary","processor":"thumb",)"
                         R"("base":"0xfffffffc"})"),
            0);
  EXPECT_EQ(neverd_session_load(Session, Path.c_str()), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("4 GiB"),
            std::string::npos);
}

/// Six calls of a two-argument function, and the function, as a System V or
/// a Windows x86-64 compiler emits them; \p Add is where the function starts.
std::string twoArgumentProgram(bool Windows, size_t &Add) {
  constexpr unsigned Calls = 6;
  constexpr size_t CallBytes = 15, FrameBytes = 4;
  const auto le32 = [](std::string &Code, uint32_t Value) {
    for (unsigned Byte = 0; Byte < 4; ++Byte)
      Code += static_cast<char>(Value >> (8 * Byte));
  };
  std::string Code;
  // Windows reserves the home slots of a callee's arguments.
  if (Windows)
    Code.append("\x48\x83\xec\x28", FrameBytes); // sub rsp, 0x28
  const size_t Returns =
      Code.size() + Calls * CallBytes + (Windows ? FrameBytes : 0) + 1;
  Add = (Returns + 15) & ~size_t(15);
  for (unsigned I = 0; I < Calls; ++I) {
    // mov second, 2*I+2; mov first, 2*I+1; call add -- edx and ecx under
    // Windows, esi and edi under System V.
    Code += static_cast<char>(Windows ? 0xba : 0xbe);
    le32(Code, 2 * I + 2);
    Code += static_cast<char>(Windows ? 0xb9 : 0xbf);
    le32(Code, 2 * I + 1);
    Code += '\xe8';
    le32(Code, static_cast<uint32_t>(Add - (Code.size() + 4)));
  }
  if (Windows)
    Code.append("\x48\x83\xc4\x28", FrameBytes); // add rsp, 0x28
  Code += '\xc3';
  Code.resize(Add, '\xcc');
  // lea eax, [first+second]; ret
  Code.append(Windows ? "\x8d\x04\x11" : "\x8d\x04\x37", 3);
  Code += '\xc3';
  return Code;
}

/// The parameter count of \p Name's definition in decompiled \p Source.
int parameterCount(const std::string &Source, const std::string &Name) {
  const size_t At = Source.find(Name + "(");
  if (At == std::string::npos)
    return -1;
  const size_t Open = At + Name.size() + 1, Close = Source.find(')', Open);
  const llvm::StringRef Inside =
      llvm::StringRef(Source).slice(Open, Close).trim();
  return Inside.empty() || Inside == "void"
             ? 0
             : static_cast<int>(Inside.count(',')) + 1;
}

TEST_F(SessionCAPITest, ABinaryFileAtZeroStartsAtItsEntry) {
  // bl 0x10; ret; two zero words; mov x0, #1; ret: AArch64 code loaded at
  // zero, as a kernel Image is, whose entry is its first byte.
  std::string Code;
  for (const uint32_t Word :
       {0x94000004u, 0xD65F03C0u, 0u, 0u, 0xD2800020u, 0xD65F03C0u})
    for (int Shift = 0; Shift < 32; Shift += 8)
      Code.push_back(static_cast<char>(Word >> Shift));
  const auto Path = write("image-at-zero.bin", Code);
  ASSERT_EQ(neverd_session_set_load_options(
                Session, R"({"loader":"binary","processor":"aarch64"})"),
            0)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(neverd_session_entry_addr(Session), 0u);
  const std::string Entries = takeString(neverd_entrypoints_json(Session));
  EXPECT_NE(Entries.find("\"entry\""), std::string::npos) << Entries;
  ASSERT_GT(neverd_session_discover_functions(Session), 0);
  EXPECT_GE(neverd_func_find_by_addr(Session, 0), 0);
  EXPECT_GE(neverd_func_find_by_addr(Session, 0x10), 0);
  // Code no function lists still disassembles, named for its address.
  const std::string Loose = takeString(neverd_disasm_text(Session, "0x8", 0));
  EXPECT_NE(Loose.find("sub_8"), std::string::npos) << Loose;
}

TEST_F(SessionCAPITest, BinaryFilesDecompileUnderThePlatformTheirCodeShows) {
  for (const bool Windows : {false, true}) {
    size_t Add = 0;
    const auto Path = write(Windows ? "windows.bin" : "sysv.bin",
                            twoArgumentProgram(Windows, Add));
    neverd_session_t Program = neverd_session_create();
    ASSERT_EQ(neverd_session_set_load_options(
                  Program, R"({"loader":"binary","processor":"x86_64",)"
                           R"("base":"0x400000"})"),
              0);
    ASSERT_EQ(neverd_session_load(Program, Path.c_str()), 1)
        << takeString(neverd_last_error(Program));
    auto Load = llvm::json::parse(
        takeString(neverd_session_load_options_json(Program)));
    ASSERT_TRUE(static_cast<bool>(Load));
    EXPECT_EQ(Load->getAsObject()->getString("platform"),
              Windows ? "windows" : "sysv");
    EXPECT_EQ(Load->getAsObject()->getString("platform_source"), "detected");
    // Two arguments in rcx and rdx under Windows, not four with phantom rdi
    // and rsi, as a System V reading gives.
    const uint64_t AddVA = 0x400000 + Add;
    const std::string Source = takeString(neverd_decompile(Program, AddVA));
    EXPECT_EQ(parameterCount(Source, "sub_" + llvm::utohexstr(AddVA)), 2)
        << Source << takeString(neverd_last_error(Program));
    neverd_session_destroy(Program);
  }
  // A platform the user names is theirs, the code notwithstanding.
  size_t Add = 0;
  const auto Path = write("named.bin", twoArgumentProgram(true, Add));
  ASSERT_EQ(neverd_session_set_load_options(
                Session, R"({"loader":"binary","processor":"x86_64",)"
                         R"("base":"0x400000","platform":"sysv"})"),
            0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto Load =
      llvm::json::parse(takeString(neverd_session_load_options_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Load));
  EXPECT_EQ(Load->getAsObject()->getString("platform"), "sysv");
  EXPECT_EQ(Load->getAsObject()->getString("platform_source"), "user");
  EXPECT_EQ(neverd_session_set_load_options(
                Session, R"({"loader":"binary","processor":"x86_64",)"
                         R"("platform":"beos"})"),
            -1);
}

struct SessionLoadStop {
  std::string Phase;
  std::string Detail;
  bool Requested = false;
  static void progress(void *User, const char *Phase, unsigned long long Done,
                       unsigned long long, const char *Detail) {
    auto &State = *static_cast<SessionLoadStop *>(User);
    if (State.Phase == Phase && Done > 0 &&
        (State.Detail.empty() || State.Detail == Detail))
      State.Requested = true;
  }
  static int stop(void *User) {
    return static_cast<SessionLoadStop *>(User)->Requested;
  }
};

TEST_F(SessionCAPITest, CancelledLoadingPreservesImageAnalysisAndEdits) {
  const auto Original = write("original.elf", makeNativeELF(false));
  auto Other = makeNativeELF(true);
  Other.resize(3 * 1024 * 1024, '\0');
  const auto Replacement = write("replacement.elf", Other);
  constexpr neverd_va_t Entry = 0x400078;
  ASSERT_EQ(neverd_session_load(Session, Original.c_str()), 1);
  ASSERT_GT(neverd_session_discover_functions(Session), 0);
  neverd_annotation_set(Session, Entry, "review in progress");
  const auto Name = takeString(neverd_func_name(Session, 0));
  ASSERT_EQ(neverd_rename_func(Session, Name.c_str(), "reviewed_function"), 0);
  const auto Before = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Before.empty()) << takeString(neverd_last_error(Session));
  const auto Low = takeString(neverd_ir_low(Session, Entry));
  const auto Renames = takeString(neverd_renames_json(Session));
  const auto Digest = takeString(neverd_session_input_sha256(Session));
  const auto Revision = neverd::sdk::toSession(Session)->FunctionListRevision;
  auto Clear = llvm::make_scope_exit(
      [&] { neverd_session_set_load_progress(Session, nullptr, nullptr); });
  for (const auto *Phase :
       {"hash", "copy", "parse", "load-discovery", "metadata", "platform",
        "debug", "debug-apply", "ready"}) {
    SCOPED_TRACE(Phase);
    SessionLoadStop Stop{Phase, {}};
    neverd_session_set_load_progress(Session, SessionLoadStop::progress, &Stop);
    EXPECT_EQ(neverd_session_load_cancellable(Session, Replacement.c_str(),
                                              SessionLoadStop::stop, &Stop),
              -2);
    EXPECT_TRUE(Stop.Requested);
    EXPECT_NE(takeString(neverd_last_error(Session)).find("cancelled"),
              std::string::npos);
    EXPECT_EQ(neverd_session_is_loaded(Session), 1);
    EXPECT_EQ(takeString(neverd_session_file_path(Session)), Original);
    EXPECT_EQ(takeString(neverd_session_input_sha256(Session)), Digest);
    EXPECT_EQ(takeString(neverd_annotation_get(Session, Entry)),
              "review in progress");
    EXPECT_EQ(takeString(neverd_renames_json(Session)), Renames);
    EXPECT_EQ(neverd::sdk::toSession(Session)->FunctionListRevision, Revision);
    EXPECT_EQ(neverd::sdk::toSession(Session)->LoadProgressCb.Stop, nullptr);
    EXPECT_EQ(takeString(neverd_ir_low(Session, Entry)), Low);
    EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Before);
    neverd_session_set_load_progress(Session, nullptr, nullptr);
  }
  // A new architecture and its complete contents publish only on success.
  ASSERT_EQ(neverd_session_load_cancellable(Session, Replacement.c_str(),
                                            nullptr, nullptr),
            1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_file_path(Session)), Replacement);
  EXPECT_NE(takeString(neverd_session_input_sha256(Session)), Digest);
  EXPECT_EQ(takeString(neverd_annotations_json(Session)), "[]");
  EXPECT_EQ(neverd::sdk::toSession(Session)->Img.Arch, neverd::Arch::AArch64);
  EXPECT_FALSE(takeString(neverd_decompile(Session, Entry)).empty());
}

TEST_F(SessionCAPITest, CancelledFirstLoadIsDistinctFromFailureAndRetryable) {
  const auto Path = write("first.elf", makeNativeELF(false));
  auto Stop = [](void *) { return 1; };
  EXPECT_EQ(
      neverd_session_load_cancellable(nullptr, Path.c_str(), Stop, nullptr), 0);
  EXPECT_EQ(
      neverd_session_load_cancellable(Session, Path.c_str(), Stop, nullptr),
      -2);
  EXPECT_EQ(neverd_session_is_loaded(Session), 0);
  EXPECT_EQ(neverd_func_count(Session), 0);
  EXPECT_EQ(neverd_session_load_cancellable(Session, nullptr, nullptr, nullptr),
            0);
  EXPECT_EQ(
      neverd_session_load_cancellable(Session, Path.c_str(), nullptr, nullptr),
      1);
  EXPECT_EQ(neverd_session_is_loaded(Session), 1);
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(SessionCAPITest, CancelledPDBPublicsLeaveTheOldSessionAndCanRetry) {
  const auto Original = write("original.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Original.c_str()), 1);
  neverd_annotation_set(Session, 0, "old review");
  const auto Fixtures = std::filesystem::path(__FILE__).parent_path() /
                        "safety" / "fixtures" / "binaries";
  const auto PDB = (Fixtures / "safety_cases_pe_x64.pdb").string();
  std::ifstream Input(Fixtures / "safety_cases_pe_x64.exe", std::ios::binary);
  const auto Replacement =
      write("replacement.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  neverd_session_set_pdb_path(Session, PDB.c_str());
  SessionLoadStop Stop{"debug", "pdb publics"};
  neverd_session_set_load_progress(Session, SessionLoadStop::progress, &Stop);
  auto Clear = llvm::make_scope_exit(
      [&] { neverd_session_set_load_progress(Session, nullptr, nullptr); });
  ASSERT_EQ(neverd_session_load_cancellable(Session, Replacement.c_str(),
                                            SessionLoadStop::stop, &Stop),
            -2)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(Stop.Requested);
  EXPECT_EQ(takeString(neverd_session_file_path(Session)), Original);
  EXPECT_EQ(takeString(neverd_annotation_get(Session, 0)), "old review");
  Stop.Requested = false;
  Stop.Phase.clear();
  ASSERT_EQ(neverd_session_load_cancellable(Session, Replacement.c_str(),
                                            SessionLoadStop::stop, &Stop),
            1)
      << takeString(neverd_last_error(Session));
  EXPECT_GE(neverd_func_find_by_name(Session, "tainted_stack_overflow"), 0);
  EXPECT_EQ(takeString(neverd_annotations_json(Session)), "[]");
}

TEST_F(SessionCAPITest, InputSha256IsTheHashOfTheLoadedFile) {
  const auto Expected = [](const std::string &Bytes) {
    return llvm::toHex(llvm::SHA256::hash(llvm::arrayRefFromStringRef(Bytes)),
                       /*LowerCase=*/true);
  };
  EXPECT_EQ(takeString(neverd_session_input_sha256(Session)), "");
  // The loader's hash for a native image, and the dashboard reports the same.
  const std::string Native = makeNativeELF(false);
  const auto NativePath = write("hashed.elf", Native);
  ASSERT_EQ(neverd_session_load(Session, NativePath.c_str()), 1);
  EXPECT_EQ(takeString(neverd_session_input_sha256(Session)), Expected(Native));
  auto Dashboard =
      llvm::json::parse(takeString(neverd_dashboard_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Dashboard));
  EXPECT_EQ(Dashboard->getAsObject()
                ->getObject("hashes")
                ->getString("sha256")
                .value_or(""),
            Expected(Native));
  // An input its loader does not hash is hashed from its file.
  const std::string Contract = "6001600055";
  const auto ContractPath = write("hashed.evm", Contract);
  ASSERT_EQ(neverd_session_load(Session, ContractPath.c_str()), 1);
  EXPECT_EQ(takeString(neverd_session_input_sha256(Session)),
            Expected(Contract));
}

TEST_F(SessionCAPITest, SidecarWritesRecordInputAndKeepAMatchingManifest) {
  const std::string Path = write("recorded.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  neverd_annotation_set(Session, 0, "persisted note");
  ASSERT_EQ(neverd_annotations_save(Session), 0);
  const auto ManifestPath = Path + ".neverd/project.json";
  const auto ReadManifest = [&] {
    std::ifstream Input(ManifestPath, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(Input),
                       std::istreambuf_iterator<char>());
  };
  auto Manifest = llvm::json::parse(ReadManifest());
  ASSERT_TRUE(bool(Manifest));
  auto *Root = Manifest->getAsObject();
  ASSERT_NE(Root, nullptr);
  const auto *Input = Root->getObject("input");
  ASSERT_NE(Input, nullptr);
  const auto Digest = takeString(neverd_session_input_sha256(Session));
  ASSERT_FALSE(Digest.empty());
  EXPECT_EQ(Input->getString("sha256"), Digest);
  EXPECT_EQ(Input->getString("name"), "recorded.evm");
  EXPECT_EQ(Input->getInteger("size"), 10);
  auto View = llvm::json::parse(takeString(neverd_project_json(Session)));
  ASSERT_TRUE(bool(View));
  ASSERT_NE(View->getAsObject(), nullptr);
  EXPECT_EQ(View->getAsObject()->getBoolean("matches"), true);
  ASSERT_NE(View->getAsObject()->getObject("recorded"), nullptr);
  EXPECT_EQ(View->getAsObject()->getObject("recorded")->getString("sha256"),
            Digest);
  // Recording the same input preserves other project metadata byte for byte.
  (*Root)["extension"] = "retained";
  {
    std::ofstream Output(ManifestPath, std::ios::binary);
    Output << llvm::formatv("{0:2}", *Manifest).str() << '\n';
    ASSERT_TRUE(Output.good());
  }
  const auto Before = ReadManifest();
  ASSERT_EQ(neverd_project_record(Session), 0);
  EXPECT_EQ(ReadManifest(), Before);
}

TEST_F(SessionCAPITest, FunctionsAreFoundUnderTheNamesTheyHaveNow) {
  // A function is found under the name the list gives it now: each rename,
  // reload of the renames and rename of its address changes that name.
  const std::string Path = write("names.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "reviewed_entry"), -1);
  ASSERT_EQ(neverd_rename_func(Session, "evm_entry", "reviewed_entry"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "reviewed_entry"), 0);
  // The name it had before the rename still finds it.
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);

  write("names.evm.neverd/renames.json", "[]");
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "reviewed_entry"), -1);

  ASSERT_EQ(
      neverd_rename_addr(Session, neverd_func_entry(Session, 0), "by_address"),
      0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "by_address");
  EXPECT_EQ(neverd_func_find_by_name(Session, "by_address"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
}

TEST_F(SessionCAPITest, ReloadingRenamesRestoresNamesRemovedFromTheSidecar) {
  const std::string Original = write("original.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Original.c_str()), 1);
  ASSERT_EQ(neverd_rename_func(Session, "evm_entry", "reviewed_entry"), 0);
  ASSERT_EQ(takeString(neverd_func_name(Session, 0)), "reviewed_entry");

  write("original.evm.neverd/renames.json", "invalid JSON");
  EXPECT_NE(neverd_renames_load(Session), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "reviewed_entry");

  write("original.evm.neverd/renames.json", "[]");
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(takeString(neverd_renames_json(Session)), "[]");
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "evm_entry");
}

TEST_F(SessionCAPITest, FindingByNameFollowsNamesReadAgain) {
  const std::string Path = write("again.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_func_entry(Session, 0);
  ASSERT_EQ(neverd_rename_take(Session, Entry, "read_again"), 0);
  const std::string Table = takeString(neverd_renames_json(Session));
  ASSERT_EQ(neverd_rename_take(Session, Entry, nullptr), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  // The table read again from its file names the function otherwise: what
  // finds it by name reads the list as it is now.
  write("again.evm.neverd/renames.json", Table);
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "read_again"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  // Read again to the same names, it still finds them.
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "read_again"), 0);
  write("again.evm.neverd/renames.json", "[]");
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  EXPECT_LT(neverd_func_find_by_name(Session, "read_again"), 0);
  // A name the list takes without telling what finds names: the next lookup
  // reads the list again.
  ASSERT_EQ(neverd_rename_func(Session, "evm_entry", "renamed_in_list"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "renamed_in_list"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
}

TEST_F(SessionCAPITest, TakingANameReadsAsLoadingItsTable) {
  const std::string Path = write("take.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_func_entry(Session, 0);
  const auto Data = Entry + 0x100;
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  // A name of data reaches no function; a function's reaches its row and what
  // finds it by name.
  ASSERT_EQ(neverd_rename_take(Session, Data, "taken_data"), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "evm_entry");
  ASSERT_EQ(neverd_rename_take(Session, Entry, "taken_entry"), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "taken_entry");
  EXPECT_EQ(neverd_func_find_by_name(Session, "taken_entry"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  EXPECT_EQ(neverd_func_find_by_addr(Session, Entry), 0);
  // The session that reads the same table from its file holds the same.
  const std::string Taken = takeString(neverd_renames_json(Session));
  const std::string Other = write("load.evm", "6001600055");
  write("load.evm.neverd/renames.json", Taken);
  neverd_session_t Loaded = neverd_session_create();
  ASSERT_EQ(neverd_session_load(Loaded, Other.c_str()), 1);
  EXPECT_EQ(takeString(neverd_renames_json(Loaded)), Taken);
  EXPECT_EQ(takeString(neverd_func_name(Loaded, 0)), "taken_entry");
  neverd_session_destroy(Loaded);
  // Given up, the function reads as it did, and a table without it loads the
  // same over a name kept.
  ASSERT_EQ(neverd_rename_take(Session, Entry, nullptr), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "evm_entry");
  EXPECT_EQ(neverd_func_find_by_name(Session, "evm_entry"), 0);
  EXPECT_LT(neverd_func_find_by_name(Session, "taken_entry"), 0);
  ASSERT_EQ(neverd_rename_take(Session, Data, nullptr), 0);
  EXPECT_EQ(takeString(neverd_renames_json(Session)), "[]");
  // Loading a table over what was taken moves only what differs.
  ASSERT_EQ(neverd_rename_take(Session, Entry, "taken_again"), 0);
  write("take.evm.neverd/renames.json", Taken);
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "taken_entry");
  EXPECT_EQ(takeString(neverd_renames_json(Session)), Taken);
  write("take.evm.neverd/renames.json", "[]");
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "evm_entry");
}

TEST_F(SessionCAPITest,
       ReloadingAbsentSidecarsDiscardsStagedNotesAndDeletedRenames) {
  const std::string Path = write("reload.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  neverd_annotation_set(Session, 0, "discard this unsaved note");
  ASSERT_FALSE(std::filesystem::exists(Path + ".neverd/annotations.json"));
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  EXPECT_TRUE(takeString(neverd_annotation_get(Session, 0)).empty());

  ASSERT_EQ(neverd_rename_func(Session, "evm_entry", "reviewed_entry"), 0);
  ASSERT_TRUE(std::filesystem::remove(Path + ".neverd/renames.json"));
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "evm_entry");
  EXPECT_EQ(takeString(neverd_renames_json(Session)), "[]");
}

#ifndef _WIN32
TEST_F(SessionCAPITest,
       FailedSidecarWritesReturnErrorsAndPreservePreviousFiles) {
  const std::string Path = write("write-failure.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_EQ(neverd_annotations_save(Session), 0);
  ASSERT_EQ(neverd_renames_save(Session), 0);
  ASSERT_EQ(neverd_func_count(Session), 1);
  ASSERT_EXIT(
      {
        struct rlimit Limit;
        if (getrlimit(RLIMIT_FSIZE, &Limit) != 0)
          _exit(2);
        Limit.rlim_cur = 1;
        if (setrlimit(RLIMIT_FSIZE, &Limit) != 0)
          _exit(3);
        std::signal(SIGXFSZ, SIG_IGN);
        neverd_annotation_set(Session, 0, "staged note");
        if (neverd_annotations_save(Session) == 0)
          _exit(4);
        if (takeString(neverd_last_error(Session)).empty())
          _exit(5);
        if (neverd_rename_func(Session, "evm_entry", "failed_name") == 0)
          _exit(6);
        if (takeString(neverd_func_name(Session, 0)) != "evm_entry")
          _exit(7);
        // The files the first saves wrote, as a project table is written:
        // indented, with a final line break.
        for (const char *Suffix :
             {".neverd/annotations.json", ".neverd/renames.json"}) {
          std::ifstream Input(Path + Suffix);
          std::string Text((std::istreambuf_iterator<char>(Input)),
                           std::istreambuf_iterator<char>());
          if (Text != "[]\n")
            _exit(8);
        }
        _exit(0);
      },
      ::testing::ExitedWithCode(0), ".*");
}
#endif

TEST_F(SessionCAPITest, MinGWImportVariableCallsReachTheirFunction) {
  // A call through MinGW's `__imp_add_one`, which no code changes, calls
  // add_one; one through `__imp_twice`, which its lazy binding rewrites, goes
  // through the variable.  Both routes agree.
  const auto Fixture = std::filesystem::path(__FILE__).parent_path() /
                       "loader" / "fixtures" / "mingw_imp_slots.exe";
  std::ifstream Input(Fixture, std::ios::binary);
  const std::string Exe =
      write("mingw_imp_slots.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int Index = neverd_func_find_by_name(Session, "entry");
  ASSERT_GE(Index, 0);
  const neverd_va_t Entry = neverd_func_entry(Session, Index);
  const std::string Source = takeString(neverd_decompile(Session, Entry));
  // The unprototyped call retains its word-sized integer carrier even for
  // a small literal; default argument promotions alone would pass an int.
  EXPECT_NE(Source.find("add_one((uint64_t)1)"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("imp_add_one"), std::string::npos) << Source;
  // Neither `twice(2)` nor `bind_twice(2)`: the variable it calls through.
  EXPECT_EQ(Source.find("twice(2)"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("twice((uint64_t)2)"), std::string::npos) << Source;
  const std::string Llvm = takeString(neverd_decompile_llvm(Session, Entry));
  EXPECT_NE(Llvm.find("add_one("), std::string::npos) << Llvm;
  EXPECT_EQ(Llvm.find("twice(2)"), std::string::npos) << Llvm;
}

TEST_F(SessionCAPITest, LLVMCReadsAPointerTableAmongCodeAsData) {
  // The fixture keeps a pointer table among its code, as GNU ld keeps
  // __CTOR_LIST__ in .text, and reads it through a pointer in .data.  Taken
  // for a pointer to code that no function owns, it made the emitter refuse
  // every function that touched .data; the table's entry is a function's
  // address, not a stale one.
  const auto Fixture = std::filesystem::path(__FILE__).parent_path() /
                       "loader" / "fixtures" / "mingw_text_data.exe";
  std::ifstream Input(Fixture, std::ios::binary);
  const std::string Exe =
      write("mingw_text_data.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int Index = neverd_func_find_by_name(Session, "call_second");
  ASSERT_GE(Index, 0);
  const std::string Source = takeString(
      neverd_decompile_llvm(Session, neverd_func_entry(Session, Index)));
  EXPECT_NE(Source.find("call_second("), std::string::npos)
      << takeString(neverd_last_error(Session));
}

TEST_F(SessionCAPITest, FailedDebugReloadPreservesLoadedImageAnalysisAndEdits) {
  const std::string Original = write("original.evm", "6001600055");
  const std::string Replacement = write("replacement.evm", "6002600055");
  ASSERT_EQ(neverd_session_load(Session, Original.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  const std::string LowIR = takeString(neverd_ir_low(Session, 0));
  const std::string LLVMIR = takeString(neverd_ir_llvm(Session, 0));
  const std::string Source = takeString(neverd_decompile(Session, 0));
  ASSERT_FALSE(LowIR.empty());
  ASSERT_FALSE(LLVMIR.empty());
  ASSERT_FALSE(Source.empty());
  neverd_annotation_set(Session, 0, "retain this comment");
  ASSERT_EQ(neverd_rename_func(Session, "evm_entry", "reviewed_entry"), 0)
      << takeString(neverd_last_error(Session));
  const std::string Renames = takeString(neverd_renames_json(Session));

  for (bool PDB : {false, true}) {
    SCOPED_TRACE(PDB ? "missing PDB" : "missing MAP");
    const std::string Missing = (Directory / "absent.debug").string();
    neverd_session_set_map_path(Session, PDB ? nullptr : Missing.c_str());
    neverd_session_set_pdb_path(Session, PDB ? Missing.c_str() : nullptr);
    ASSERT_EQ(neverd_session_load(Session, Replacement.c_str()), 0);
    EXPECT_NE(takeString(neverd_last_error(Session)).find("file not found"),
              std::string::npos);
    EXPECT_EQ(neverd_session_is_loaded(Session), 1);
    EXPECT_EQ(takeString(neverd_session_file_path(Session)), Original);
    EXPECT_EQ(neverd_func_count(Session), 1);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "reviewed_entry");
    EXPECT_EQ(takeString(neverd_annotation_get(Session, 0)),
              "retain this comment");
    EXPECT_EQ(takeString(neverd_renames_json(Session)), Renames);
    std::array<unsigned char, 2> Bytes{};
    EXPECT_EQ(neverd_read_bytes(Session, 0, Bytes.data(), Bytes.size()), 2);
    EXPECT_EQ(Bytes[1], 1);
    EXPECT_EQ(neverd_session_analyze(Session), 1);
    EXPECT_EQ(takeString(neverd_ir_low(Session, 0)), LowIR);
    EXPECT_EQ(takeString(neverd_ir_llvm(Session, 0)), LLVMIR);
    EXPECT_EQ(takeString(neverd_decompile(Session, 0)), Source);
  }
}

TEST_F(SessionCAPITest, NamedPDBWithoutPEIdentityLoadsOnlyByChoice) {
  const auto Fixtures = std::filesystem::path(__FILE__).parent_path() /
                        "safety" / "fixtures" / "binaries";
  const std::string PDB = (Fixtures / "safety_cases_pe_x64.pdb").string();
  std::ifstream Input(Fixtures / "safety_cases_pe_x64.exe", std::ios::binary);
  std::string Image((std::istreambuf_iterator<char>(Input)),
                    std::istreambuf_iterator<char>());
  ASSERT_GT(Image.size(), 0x40u);
  // Without its debug data directory the PE records no CodeView identity.
  const size_t Optional =
      llvm::support::endian::read32le(Image.data() + 0x3C) + 24;
  ASSERT_LT(Optional + 2, Image.size());
  ASSERT_EQ(llvm::support::endian::read16le(Image.data() + Optional), 0x20B);
  const size_t Debug = Optional + 112 + 6 * 8;
  ASSERT_LE(Debug + 8, Image.size());
  std::fill_n(Image.begin() + Debug, 8, '\0');
  const std::string Stripped = write("stripped.exe", Image);
  constexpr neverd_va_t Overflow = 0x140001000;

  neverd_session_set_pdb_path(Session, PDB.c_str());
  ASSERT_EQ(neverd_session_load(Session, Stripped.c_str()), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("CodeView identity"),
            std::string::npos);

  EXPECT_EQ(neverd_session_set_pdb_path_ex(Session, PDB.c_str(), 2), 0);
  ASSERT_EQ(neverd_session_set_pdb_path_ex(Session, PDB.c_str(), 1), 1);
  ASSERT_EQ(neverd_session_load(Session, Stripped.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int Index = neverd_func_find_by_addr(Session, Overflow);
  ASSERT_GE(Index, 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, Index)),
            "tainted_stack_overflow");

  // Naming the PDB without the choice makes the next load strict again.
  neverd_session_set_pdb_path(Session, PDB.c_str());
  EXPECT_EQ(neverd_session_load(Session, Stripped.c_str()), 0);
}

TEST_F(SessionCAPITest, LinuxKernelLocalTypesFollowTheLoadedImage) {
  using llvm::support::endian::write32le;
  std::string Image(0x400, '\0');
  write32le(Image.data(), 0x14000010); // b +64
  write32le(Image.data() + 16, Image.size());
  write32le(Image.data() + 56, 0x644d5241);
  Image.replace(128, 14, "Linux version ");
  auto Open = [&](const char *File) {
    const auto Path = write(File, Image);
    ASSERT_EQ(
        neverd_session_set_load_options(
            Session,
            R"({"loader":"binary","processor":"aarch64","platform":"sysv"})"),
        0);
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
        << takeString(neverd_last_error(Session));
  };
  auto Detail = [&](const char *Name) {
    return takeString(neverd_local_type_json(Session, Name, nullptr));
  };
  Open("bare.Image");
  auto Headers = llvm::json::parse(Detail("list_head"));
  ASSERT_TRUE(static_cast<bool>(Headers))
      << llvm::toString(Headers.takeError());
  EXPECT_EQ(Headers->getAsObject()->getInteger("size"), 16);
  EXPECT_EQ(Headers->getAsObject()->getString("origin"), "header");
  EXPECT_TRUE(Detail("task_struct").empty());
  EXPECT_TRUE(Detail("_IO_FILE").empty());

  // A real definition wins over the fallback, even for the same spelling.
  const char Names[] = "\0int\0list_head\0cookie";
  unsigned At = 0x178;
  for (uint32_t W :
       {0x1eb9fu, 24u, 0u, 40u, 40u, uint32_t(sizeof(Names)), 1u, 0x01000000u,
        4u, 0x01000020u, 5u, 0x04000001u, 4u, 15u, 1u, 0u}) {
    write32le(Image.data() + At, W);
    At += 4;
  }
  Image.replace(At, sizeof(Names), Names, sizeof(Names));
  Open("with-types.Image");
  auto Page = llvm::json::parse(takeString(neverd_local_types_json(
      Session, R"({"origin":"btf","limit":1,"locate":"list_head"})")));
  ASSERT_TRUE(static_cast<bool>(Page)) << llvm::toString(Page.takeError());
  EXPECT_EQ(Page->getAsObject()->getInteger("total"), 1);
  EXPECT_EQ(Page->getAsObject()->getString("source"), "btf");
  auto Native = llvm::json::parse(Detail("list_head"));
  ASSERT_TRUE(static_cast<bool>(Native)) << llvm::toString(Native.takeError());
  EXPECT_EQ(Native->getAsObject()->getInteger("size"), 4);
  EXPECT_EQ(Native->getAsObject()->getString("origin"), "btf");
  EXPECT_NE(Detail("list_head").find("cookie"), std::string::npos);

  // Do not scan a non-kernel firmware image for a coincidental BTF blob.
  write32le(Image.data() + 56, 0);
  Open("not-linux.bin");
  EXPECT_TRUE(Detail("list_head").empty());
}

TEST_F(SessionCAPITest, X86BootTypesRequireTheMatchingSetupHeader) {
  using llvm::support::endian::write16le;
  using llvm::support::endian::write32le;
  std::string Image(4096, '\0');
  Image[0x1f1] = 4;
  write32le(Image.data() + 0x1f4, (Image.size() - 5 * 512) / 16);
  write16le(Image.data() + 0x1fe, 0xaa55);
  Image.replace(0x202, 4, "HdrS");
  write16le(Image.data() + 0x206, 0x20f);
  Image[0x211] = 1;
  for (bool Wide : {false, true}) {
    SCOPED_TRACE(Wide);
    Image[0x236] = Wide;
    const auto Path = write(Wide ? "kernel64.bin" : "kernel32.bin", Image);
    for (bool Mode : {false, true}) {
      const char *Load =
          Mode ? R"({"loader":"binary","processor":"x86_64","platform":"sysv"})"
               : R"({"loader":"binary","processor":"x86","platform":"sysv"})";
      ASSERT_EQ(neverd_session_set_load_options(Session, Load), 0);
      ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
          << takeString(neverd_last_error(Session));
      const auto Raw =
          takeString(neverd_local_type_json(Session, "rb_node", nullptr));
      if (Mode != Wide) {
        EXPECT_TRUE(Raw.empty());
        continue;
      }
      auto T = llvm::json::parse(Raw);
      ASSERT_TRUE(static_cast<bool>(T)) << llvm::toString(T.takeError());
      EXPECT_EQ(T->getAsObject()->getInteger("size"), Wide ? 24 : 12);
      EXPECT_EQ(T->getAsObject()->getString("origin"), "header");
    }
  }
}

TEST_F(SessionCAPITest, LocalTypesComeFromThePDB) {
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "local_types.exe", std::ios::binary);
  const std::string Exe =
      write("local_types.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  const std::string PDB = (Fixtures / "local_types.pdb").string();
  const auto parse = [&](const char *Raw) {
    auto Parsed = llvm::json::parse(takeString(Raw));
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << takeString(neverd_last_error(Session));
    return Parsed && Parsed->getAsObject() ? *Parsed->getAsObject()
                                           : llvm::json::Object();
  };

  // Without its PDB the program has no local types of its own, only those
  // of the headers that declare what a console program calls.
  neverd_session_set_pdb_search(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1);
  llvm::json::Object None = parse(neverd_local_types_json(Session, nullptr));
  EXPECT_EQ(None.getString("source"), "none");
  EXPECT_EQ(None.getObject("stats")->getObject("origins")->size(), 1u);
  EXPECT_GT(None.getObject("stats")
                ->getObject("origins")
                ->getInteger("header")
                .value_or(0),
            16000);

  neverd_session_set_pdb_path(Session, PDB.c_str());
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  llvm::json::Object List = parse(neverd_local_types_json(
      Session, R"({"filter":"THREAD","origin":"pdb"})"));
  EXPECT_EQ(List.getString("source"), "pdb");
  EXPECT_EQ(List.getString("dataModel"), "LLP64");
  ASSERT_EQ(List.getArray("types")->size(), 1u);
  EXPECT_EQ((*List.getArray("types"))[0].getAsObject()->getString("name"),
            "_THREAD_LIKE");
  EXPECT_EQ(List.getObject("stats")->getArray("nestingMismatches")->size(), 0u);
  // Pages cover the exact legacy inventory, including an ordinal gap, and
  // locate/sort/filter act on all rows rather than only the first page.
  const auto allPdb =
      parse(neverd_local_types_json(Session, R"({"origin":"pdb"})"));
  llvm::json::Array Paged;
  int64_t Offset = 0;
  do {
    const std::string Query =
        "{\"origin\":\"pdb\",\"limit\":2,\"offset\":" + std::to_string(Offset) +
        "}";
    auto Page = parse(neverd_local_types_json(Session, Query.c_str()));
    ASSERT_EQ(Page.getInteger("offset"), Offset);
    ASSERT_EQ(Page.getInteger("total"), allPdb.getArray("types")->size());
    for (const auto &Row : *Page.getArray("types"))
      Paged.push_back(Row);
    const int64_t Next = *Page.getInteger("next_offset");
    ASSERT_GT(Next, Offset);
    Offset = Next;
  } while (Offset < static_cast<int64_t>(allPdb.getArray("types")->size()));
  EXPECT_EQ(Paged, *allPdb.getArray("types"));
  const auto Located = parse(neverd_local_types_json(
      Session,
      R"({"origin":"pdb","limit":1,"locate":"_THREAD_LIKE","sort":"name","descending":true})"));
  ASSERT_TRUE(Located.getInteger("index"));
  EXPECT_EQ(Located.getArray("types")->front().getAsObject()->getString("name"),
            "_THREAD_LIKE");
  for (const char *Bad :
       {R"({"limit":0})", R"({"offset":-1})", R"({"limit":513})",
        R"({"limit":true})", R"({"sort":"missing"})", R"({"descending":1})"})
    EXPECT_EQ(neverd_local_types_json(Session, Bad), nullptr) << Bad;
  // A console program joins the user mode headers after its PDB, then the
  // kernel's for the few native routines only it declares.  phnt's native
  // API declares KUSER_SHARED_DATA in user mode, so the kernel's, laid out
  // with records user mode lays out otherwise, does not join.
  const llvm::json::Array *Headers = List.getArray("headers");
  ASSERT_TRUE(Headers && Headers->size() == 2u);
  const llvm::json::Object &User = *(*Headers)[0].getAsObject();
  EXPECT_EQ(User.getString("name"), "windows-user-x64");
  EXPECT_EQ(User.getArray("conflicts")->size(), 0u);
  const llvm::json::Object &Native = *(*Headers)[1].getAsObject();
  EXPECT_EQ(Native.getString("name"), "windows-kernel-x64");
  EXPECT_EQ(Native.getArray("conflicts")->size(), 0u);

  llvm::json::Object Thread =
      parse(neverd_local_type_json(Session, "_THREAD_LIKE", nullptr));
  EXPECT_EQ(Thread.getInteger("size"), 24);
  EXPECT_EQ(Thread.getArray("members")->size(), 5u);

  const std::string Header = takeString(neverd_local_types_source(
      Session, R"({"types":["_DEVICE"],"asserts":true})"));
  EXPECT_NE(Header.find("struct _LIST_ENTRY\n{"), std::string::npos);
  EXPECT_NE(Header.find("struct _DEVICE\n{"), std::string::npos);
  EXPECT_NE(Header.find("static_assert(sizeof(struct _DEVICE) == 0x58"),
            std::string::npos);
  const std::string Rust = takeString(neverd_local_types_source(
      Session,
      R"({"language":"rust","types":["_PACKED"],"dependencies":false})"));
  EXPECT_NE(Rust.find("#[repr(C, packed(1))]"), std::string::npos);
  EXPECT_NE(Rust.find("pub Value: u32,"), std::string::npos);
  // Rust names builtins as Windows does when asked, with the aliases.
  const std::string RustWindows = takeString(neverd_local_types_source(
      Session,
      R"({"language":"rust","spelling":"windows","types":["_PACKED"]})"));
  EXPECT_NE(RustWindows.find("pub type ULONG = u32;\n"), std::string::npos);
  EXPECT_NE(RustWindows.find("pub Value: ULONG,"), std::string::npos);
  // A spelling the language does not take fails, saying which it takes.
  EXPECT_EQ(neverd_local_types_source(
                Session, R"({"language":"rust","spelling":"keywords"})"),
            nullptr);
  EXPECT_EQ(takeString(neverd_last_error(Session)),
            "rust names builtins as portable or windows, not keywords");
  EXPECT_EQ(neverd_local_types_source(
                Session, R"({"language":"go","spelling":"keywords"})"),
            nullptr);
  EXPECT_EQ(takeString(neverd_last_error(Session)),
            "go names builtins as portable or windows, not keywords");
  // IDA's spelling, Microsoft's sized integers, does not render.
  EXPECT_EQ(neverd_local_types_source(Session,
                                      R"({"language":"c","spelling":"ida"})"),
            nullptr);
  EXPECT_EQ(takeString(neverd_last_error(Session)),
            "\"spelling\" must be portable, windows or keywords");
  const std::string GoWindows = takeString(neverd_local_types_source(
      Session,
      R"({"language":"go","spelling":"windows","types":["_PACKED"]})"));
  EXPECT_NE(GoWindows.find("type ULONG = uint32\n"), std::string::npos);
  // Python is ctypes, its checks run as the module does.
  const std::string Python = takeString(neverd_local_types_source(
      Session, R"({"language":"python","types":["_PACKED"],"asserts":true})"));
  EXPECT_NE(Python.find("class _PACKED(ctypes.Structure):"), std::string::npos)
      << Python;
  EXPECT_NE(Python.find("assert ctypes.sizeof(_PACKED) == 0x7"),
            std::string::npos);
  EXPECT_EQ(neverd_local_types_source(
                Session, R"({"language":"python","spelling":"keywords"})"),
            nullptr);
  EXPECT_EQ(takeString(neverd_last_error(Session)),
            "python names builtins as portable or windows, not keywords");
  // JavaScript reads through a DataView, its accessors checked within
  // their record.
  const std::string Script = takeString(neverd_local_types_source(
      Session,
      R"({"language":"javascript","types":["_PACKED"],"asserts":true})"));
  EXPECT_NE(Script.find("export class _PACKED {"), std::string::npos) << Script;
  EXPECT_NE(Script.find("check(_PACKED, (r) => {"), std::string::npos);
  EXPECT_EQ(neverd_local_types_source(
                Session, R"({"language":"javascript","spelling":"keywords"})"),
            nullptr);
  EXPECT_EQ(takeString(neverd_last_error(Session)),
            "javascript names builtins as portable or windows, not keywords");
  // Lua reads through string.unpack, its accessors checked as it runs.
  const std::string Lua = takeString(neverd_local_types_source(
      Session, R"({"language":"lua","types":["_PACKED"],"asserts":true})"));
  EXPECT_NE(Lua.find("local T = record(\"_PACKED\", 0x7)"), std::string::npos)
      << Lua;
  EXPECT_NE(Lua.find("check(M._PACKED, function(r)"), std::string::npos);
  EXPECT_EQ(neverd_local_types_source(
                Session, R"({"language":"lua","spelling":"keywords"})"),
            nullptr);
  EXPECT_EQ(takeString(neverd_last_error(Session)),
            "lua names builtins as portable or windows, not keywords");
  // Prototypes render in C and C++; asked of another language, they fail.
  EXPECT_EQ(neverd_local_types_source(
                Session, R"({"language":"rust","prototypes":true})"),
            nullptr);
  EXPECT_EQ(takeString(neverd_last_error(Session)),
            "\"prototypes\" render in c and cpp, not rust");

  EXPECT_EQ(neverd_local_type_json(Session, "_NO_SUCH_TYPE", nullptr), nullptr);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("_NO_SUCH_TYPE"),
            std::string::npos);
  EXPECT_EQ(neverd_local_types_source(Session, R"({"language":"pascal"})"),
            nullptr);
  EXPECT_EQ(neverd_local_types_json(Session, "[1]"), nullptr);
}

TEST(SessionCAPILocalTypes, LanguagesSayHowEachNamesBuiltins) {
  // Without a program, what each language takes, for a frontend's choices
  // and an agent's.
  auto Parsed = llvm::json::parse(takeString(neverd_types_languages_json()));
  ASSERT_TRUE(static_cast<bool>(Parsed));
  const llvm::json::Array *Languages =
      Parsed->getAsObject()->getArray("languages");
  ASSERT_NE(Languages, nullptr);
  std::map<std::string, std::pair<std::string, std::string>> Taken;
  // Which languages read back, and which render prototypes.
  std::string Reads, Prototypes;
  for (const llvm::json::Value &Value : *Languages) {
    const llvm::json::Object &Language = *Value.getAsObject();
    std::string Spellings;
    for (const llvm::json::Value &Id : *Language.getArray("spellings"))
      Spellings += (Spellings.empty() ? "" : " ") + Id.getAsString()->str();
    const std::string Id = Language.getString("id")->str();
    Taken[Id] = {Language.getString("spelling")->str(), Spellings};
    if (Language.getBoolean("reads").value_or(false))
      Reads += (Reads.empty() ? "" : " ") + Id;
    if (Language.getBoolean("prototypes").value_or(false))
      Prototypes += (Prototypes.empty() ? "" : " ") + Id;
  }
  // Every language spells exact widths unless asked, and lists them first.
  using Choice = std::pair<std::string, std::string>;
  EXPECT_EQ(Taken["c"], Choice("portable", "portable windows keywords"));
  EXPECT_EQ(Taken["cpp"], Choice("portable", "portable windows keywords"));
  EXPECT_EQ(Taken["rust"], Choice("portable", "portable windows"));
  EXPECT_EQ(Taken["go"], Choice("portable", "portable windows"));
  EXPECT_EQ(Taken["python"], Choice("portable", "portable windows"));
  EXPECT_EQ(Taken["javascript"], Choice("portable", "portable windows"));
  EXPECT_EQ(Taken["lua"], Choice("portable", "portable windows"));
  EXPECT_EQ(Reads, "c cpp rust go");
  EXPECT_EQ(Prototypes, "c cpp");
}

TEST_F(SessionCAPITest, LocalTypeNamesReadAheadLeaveDeclarationsAsTheyRead) {
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "local_types.exe", std::ios::binary);
  const std::string Exe =
      write("local_types.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  const std::string PDB = (Fixtures / "local_types.pdb").string();
  neverd_session_t Plain = neverd_session_create();
  ASSERT_NE(Plain, nullptr);
  for (neverd_session_t Each : {Session, Plain}) {
    neverd_session_set_pdb_path(Each, PDB.c_str());
    ASSERT_EQ(neverd_session_load(Each, Exe.c_str()), 1)
        << takeString(neverd_last_error(Each));
  }
  // Before the session reads its local types there is nothing to read ahead,
  // and the error a caller has not read yet stays.
  EXPECT_EQ(neverd_local_types_declare(Session, "", R"({"language":"x"})"),
            nullptr);
  const std::string Error = takeString(neverd_last_error(Session));
  ASSERT_FALSE(Error.empty());
  EXPECT_EQ(neverd_local_types_prepare(Session), 0);
  EXPECT_EQ(takeString(neverd_last_error(Session)), Error);
  for (neverd_session_t Each : {Session, Plain})
    ASSERT_NE(takeString(neverd_local_types_json(Each, nullptr)), "");
  EXPECT_EQ(neverd_local_types_prepare(Session), 1);
  EXPECT_EQ(neverd_local_types_prepare(Session), 1);
  std::string Last;
  // Each declaration reads as it reads where nothing was read ahead: new types
  // nothing names, one holding a type of the PDB, one the PDB names but only
  // declares, one naming a type nothing defines yet, one replacing a type of
  // the PDB (after which the names are read again in full), and the type the
  // earlier one named, which is read where that one names it.
  for (const char *Source :
       {"struct AHEAD_NEW { int value; };",
        "struct AHEAD_HOLDER { struct _DEVICE Device; char Tail; };",
        "struct _FORWARD_ONLY { int Defined; };",
        "struct AHEAD_USER { struct AHEAD_LATER *Later; };",
        "struct _THREAD_LIKE { long Replaced; };",
        "struct AHEAD_LATER { struct AHEAD_NEW New; };"}) {
    EXPECT_EQ(neverd_local_types_prepare(Session), 1);
    const std::string Ahead =
        takeString(neverd_local_types_declare(Session, Source, nullptr));
    Last = takeString(neverd_local_types_declare(Plain, Source, nullptr));
    EXPECT_EQ(Ahead, Last) << Source;
    EXPECT_EQ(takeString(neverd_local_types_json(Session, nullptr)),
              takeString(neverd_local_types_json(Plain, nullptr)))
        << Source;
  }
  // A type another names that the program no longer has, declared again: read
  // where the other names it, which the names read ahead say.
  for (neverd_session_t Each : {Session, Plain})
    ASSERT_NE(takeString(neverd_local_types_forget(Each, R"(["AHEAD_LATER"])")),
              "");
  EXPECT_EQ(neverd_local_types_prepare(Session), 1);
  const char *Again = "struct AHEAD_LATER { long Again; };";
  const std::string Ahead =
      takeString(neverd_local_types_declare(Session, Again, nullptr));
  Last = takeString(neverd_local_types_declare(Plain, Again, nullptr));
  EXPECT_EQ(Ahead, Last);
  auto Named = llvm::json::parse(Last);
  ASSERT_TRUE(static_cast<bool>(Named)) << Last;
  EXPECT_EQ(Named->getAsObject()->getBoolean("unread"), false) << Last;
  EXPECT_EQ(takeString(neverd_local_types_json(Session, nullptr)),
            takeString(neverd_local_types_json(Plain, nullptr)));
  neverd_session_destroy(Plain);
  EXPECT_EQ(neverd_local_types_prepare(nullptr), 0);
}

TEST_F(SessionCAPITest, NamesReadAheadLeaveNameChecksAsTheyRead) {
  // What neverd_names_prepare reads ahead, every check reads as a session that
  // read nothing ahead does: a name another address's symbol has is refused,
  // others pass, and a rename frees a symbol's name as it does there.
  const std::string Binary =
      buildProgram("names_ahead",
                   "#include <stdio.h>\n"
                   "int counter;\n"
                   "__attribute__((noinline)) int bump(int v) { counter += v; "
                   "return counter; }\n"
                   "int main(int argc, char **argv) { (void)argv; puts(\"x\"); "
                   "return bump(argc); }\n");
  ASSERT_FALSE(Binary.empty());
  // Before a binary is loaded there is nothing to read, and the error a caller
  // has not read yet stays.
  EXPECT_EQ(neverd_name_check(Session, 0, "unloaded"), -1);
  const std::string Error = takeString(neverd_last_error(Session));
  ASSERT_FALSE(Error.empty());
  EXPECT_EQ(neverd_names_prepare(Session), 0);
  EXPECT_EQ(takeString(neverd_last_error(Session)), Error);
  neverd_session_t Plain = neverd_session_create();
  ASSERT_NE(Plain, nullptr);
  for (neverd_session_t Each : {Session, Plain})
    ASSERT_EQ(neverd_session_load(Each, Binary.c_str()), 1)
        << takeString(neverd_last_error(Each));
  EXPECT_EQ(neverd_names_prepare(Session), 1);
  EXPECT_EQ(neverd_names_prepare(Session), 1);
#if defined(__APPLE__)
  const std::string Prefix = "_";
#else
  const std::string Prefix;
#endif
  const auto named = [&](const char *Name) { return Prefix + Name; };
  const auto entryOf = [&](neverd_session_t Each, const char *Name) {
    const int Index = neverd_func_find_by_name(Each, named(Name).c_str());
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? neverd_va_t(0) : neverd_func_entry(Each, Index);
  };
  const auto Bump = entryOf(Session, "bump"), Main = entryOf(Session, "main");
  ASSERT_NE(Bump, 0u);
  ASSERT_NE(Main, 0u);
  ASSERT_EQ(entryOf(Plain, "bump"), Bump);
  const auto answer = [&](neverd_session_t Each, const std::string &Name) {
    const int Result = neverd_name_check(Each, Bump, Name.c_str());
    return std::to_string(Result) + " " + takeString(neverd_last_error(Each));
  };
  const auto sameAnswers = [&] {
    for (const std::string &Name :
         {named("counter"), named("main"), named("bump"), std::string("puts"),
          std::string("entry_main"), std::string("fresh_name")})
      EXPECT_EQ(answer(Session, Name), answer(Plain, Name)) << Name;
  };
  sameAnswers();
  EXPECT_EQ(answer(Session, named("counter")).rfind("-1 ", 0), 0u);
  // Renamed, main's symbol no longer names its address, and its name is
  // free; the names read ahead still hold for the image's symbols.
  for (neverd_session_t Each : {Session, Plain})
    ASSERT_EQ(neverd_rename_addr(Each, Main, "entry_main"), 0)
        << takeString(neverd_last_error(Each));
  EXPECT_EQ(neverd_names_prepare(Session), 1);
  sameAnswers();
  EXPECT_EQ(answer(Session, named("main")).rfind("0 ", 0), 0u);
  neverd_session_destroy(Plain);
  EXPECT_EQ(neverd_names_prepare(nullptr), 0);
}

TEST_F(SessionCAPITest, LocalTypePagesKeepQueryChangesIndependent) {
  const auto Input = write("type-pages.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  auto Declared = llvm::json::parse(takeString(neverd_local_types_declare(
      Session,
      "struct Zulu { char Tag; }; struct Alpha { int Value; }; "
      "struct Middle { long long Value; };",
      nullptr)));
  ASSERT_TRUE(static_cast<bool>(Declared));
  ASSERT_TRUE(Declared->getAsObject());
  ASSERT_TRUE(Declared->getAsObject()->getArray("problems"));
  ASSERT_TRUE(Declared->getAsObject()->getArray("problems")->empty());

  const auto page = [&](const char *Query) {
    auto Parsed =
        llvm::json::parse(takeString(neverd_local_types_json(Session, Query)));
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << takeString(neverd_last_error(Session));
    return Parsed && Parsed->getAsObject() ? *Parsed->getAsObject()
                                           : llvm::json::Object();
  };
  struct QueryCase {
    const char *Query;
    std::vector<std::string> Names;
    int64_t Total, Offset, Next;
  };
  const QueryCase Cases[] = {
      {R"({"origin":"user","limit":2})", {"Zulu", "Alpha"}, 3, 0, 2},
      {R"({"origin":"user","limit":2,"offset":2})", {"Middle"}, 3, 2, 3},
      {R"({"origin":"user","limit":2,"sort":"name","descending":true})",
       {"Zulu", "Middle"},
       3,
       0,
       2},
      {R"({"origin":"user","limit":2,"sort":"name"})",
       {"Alpha", "Middle"},
       3,
       0,
       2},
      {R"({"origin":"user","limit":2,"sort":"size"})",
       {"Zulu", "Alpha"},
       3,
       0,
       2},
      {R"({"origin":"user","limit":2,"filter":"alp"})", {"Alpha"}, 1, 0, 1},
      {R"({"origin":"user","limit":2,"filter":"MID"})", {"Middle"}, 1, 0, 1},
      {R"({"origin":"pdb","limit":2})", {}, 0, 0, 0},
      {R"({"origin":"user","limit":2})", {"Zulu", "Alpha"}, 3, 0, 2},
  };
  std::vector<llvm::json::Value> Expected;
  for (const QueryCase &Case : Cases) {
    SCOPED_TRACE(Case.Query);
    auto Page = page(Case.Query);
    ASSERT_TRUE(Page.getArray("types"));
    std::vector<std::string> Names;
    for (const auto &Row : *Page.getArray("types")) {
      ASSERT_TRUE(Row.getAsObject());
      ASSERT_TRUE(Row.getAsObject()->getString("name"));
      Names.push_back(Row.getAsObject()->getString("name")->str());
    }
    EXPECT_EQ(Names, Case.Names);
    EXPECT_EQ(Page.getInteger("total"), Case.Total);
    EXPECT_EQ(Page.getInteger("offset"), Case.Offset);
    EXPECT_EQ(Page.getInteger("next_offset"), Case.Next);
    ASSERT_TRUE(Page.getObject("stats"));
    ASSERT_TRUE(Page.getObject("stats")->getObject("origins"));
    EXPECT_EQ(Page.getObject("stats")->getObject("origins")->getInteger("user"),
              3);
    Expected.emplace_back(std::move(Page));
  }
  EXPECT_EQ(Expected.front(), Expected.back());
  for (size_t I = Expected.size(); I > 0; --I) {
    SCOPED_TRACE(Cases[I - 1].Query);
    EXPECT_EQ(llvm::json::Value(page(Cases[I - 1].Query)), Expected[I - 1]);
  }
}

TEST_F(SessionCAPITest, LocalTypePagesAndRenderersRefreshAfterEdits) {
  const auto Input = write("types.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto parse = [&](const char *Raw) {
    auto Parsed = llvm::json::parse(takeString(Raw));
    EXPECT_TRUE(static_cast<bool>(Parsed));
    return Parsed && Parsed->getAsObject() ? *Parsed->getAsObject()
                                           : llvm::json::Object();
  };
  const auto list = [&] {
    return parse(
        neverd_local_types_json(Session, R"({"origin":"user","limit":2})"));
  };
  const auto layout = [&] {
    return parse(neverd_local_type_json(Session, "Editable", nullptr));
  };
  const auto source = [&] {
    return takeString(neverd_local_types_source(
        Session,
        R"({"types":["Editable"],"dependencies":false,"language":"c"})"));
  };
  EXPECT_EQ(list().getInteger("total"), 0);
  parse(neverd_local_types_declare(Session, "struct Editable { int Small; };",
                                   nullptr));
  EXPECT_EQ(list().getInteger("total"), 1);
  EXPECT_EQ(layout().getInteger("size"), 4);
  EXPECT_NE(source().find("int32_t Small;"), std::string::npos);
  parse(neverd_local_types_declare(
      Session, "struct Editable { long long Large; };", nullptr));
  EXPECT_EQ(list().getArray("types")->front().getAsObject()->getInteger("size"),
            8);
  EXPECT_EQ(layout().getInteger("size"), 8);
  EXPECT_NE(source().find("int64_t Large;"), std::string::npos);
  parse(neverd_local_types_forget(Session, R"(["Editable"])"));
  EXPECT_EQ(list().getInteger("total"), 0);
  EXPECT_EQ(neverd_local_type_json(Session, "Editable", nullptr), nullptr);
}

TEST_F(SessionCAPITest, LocalTypeLocateSurvivesAByteLimitedPage) {
  const auto Input = write("types.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  // Each row fits, but 512 long identifiers exceed the response byte limit.
  std::string Declarations, Last;
  for (unsigned I = 0; I < 512; ++I) {
    Last = "LongType" + std::to_string(I) + std::string(4096, 'x');
    Declarations += "typedef int " + Last + ";\n";
  }
  auto Declared = llvm::json::parse(takeString(
      neverd_local_types_declare(Session, Declarations.c_str(), nullptr)));
  ASSERT_TRUE(static_cast<bool>(Declared));
  ASSERT_TRUE(Declared->getAsObject());
  ASSERT_TRUE(Declared->getAsObject()->getArray("problems")->empty());
  const std::string Query =
      "{\"origin\":\"user\",\"limit\":512,\"locate\":\"" + Last + "\"}";
  auto Page = llvm::json::parse(
      takeString(neverd_local_types_json(Session, Query.c_str())));
  ASSERT_TRUE(static_cast<bool>(Page));
  ASSERT_TRUE(Page->getAsObject());
  const auto *Rows = Page->getAsObject()->getArray("types");
  ASSERT_TRUE(Rows && !Rows->empty());
  EXPECT_EQ(Page->getAsObject()->getInteger("index"), 511);
  EXPECT_EQ(Page->getAsObject()->getInteger("offset"), 511);
  EXPECT_EQ(Rows->front().getAsObject()->getString("name"), Last);
}

TEST_F(SessionCAPITest, DeclaredTypesJoinThePDBsAndStayWithTheProject) {
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "local_types.exe", std::ios::binary);
  const std::string Exe =
      write("local_types.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  const std::string PDB = (Fixtures / "local_types.pdb").string();
  const auto parse = [&](const char *Raw) {
    auto Parsed = llvm::json::parse(takeString(Raw));
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << takeString(neverd_last_error(Session));
    return Parsed && Parsed->getAsObject() ? *Parsed->getAsObject()
                                           : llvm::json::Object();
  };
  const auto size = [&](const char *Name) {
    return parse(neverd_local_type_json(Session, Name, nullptr))
        .getInteger("size");
  };
  neverd_session_set_pdb_path(Session, PDB.c_str());
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto ordinalOf = [&](llvm::StringRef Name) -> std::optional<int64_t> {
    llvm::json::Object List = parse(neverd_local_types_json(Session, nullptr));
    for (const llvm::json::Value &Row : *List.getArray("types"))
      if (Row.getAsObject()->getString("name") == Name)
        return Row.getAsObject()->getInteger("ordinal");
    return std::nullopt;
  };

  // A declaration in C over the PDB's types, naming one of them.
  llvm::json::Object Declared = parse(neverd_local_types_declare(
      Session, "struct OWNER { struct _THREAD_LIKE *Thread; long Count; };",
      nullptr));
  EXPECT_EQ(Declared.getArray("problems")->size(), 0u);
  ASSERT_EQ(Declared.getArray("types")->size(), 1u);
  EXPECT_EQ(size("OWNER"), 16);
  // One that holds a type of the PDB by value.
  Declared = parse(neverd_local_types_declare(
      Session, "struct HOLDER { struct _DEVICE Device; char Tail; };",
      R"({"language":"cpp"})"));
  EXPECT_EQ(Declared.getArray("problems")->size(), 0u);
  EXPECT_EQ(size("HOLDER"), 0x60);
  // Rust replaces a type of the PDB, keeping its ordinal.
  const std::optional<int64_t> Ordinal = ordinalOf("_PACKED");
  ASSERT_TRUE(Ordinal.has_value());
  Declared = parse(neverd_local_types_declare(
      Session, "#[repr(C)] pub struct _PACKED { pub A: u64, pub B: u64 }",
      R"({"language":"rust"})"));
  EXPECT_EQ(Declared.getArray("problems")->size(), 0u);
  EXPECT_EQ(size("_PACKED"), 16);
  EXPECT_EQ(ordinalOf("_PACKED"), Ordinal);

  // A problem says where it is and changes nothing.
  Declared = parse(neverd_local_types_declare(
      Session, "type BAD struct {\n\tX NOPE\n}", R"({"language":"go"})"));
  ASSERT_EQ(Declared.getArray("problems")->size(), 1u);
  const llvm::json::Object &Problem =
      *(*Declared.getArray("problems"))[0].getAsObject();
  EXPECT_EQ(Problem.getInteger("line"), 2);
  EXPECT_EQ(Problem.getInteger("column"), 4);
  EXPECT_EQ(neverd_local_type_json(Session, "BAD", nullptr), nullptr);
  EXPECT_EQ(neverd_local_types_declare(Session, "", R"({"language":"x"})"),
            nullptr);

  // Removing a type the declaration names leaves the declaration naming it.
  llvm::json::Object Forgot =
      parse(neverd_local_types_forget(Session, R"(["_THREAD_LIKE"])"));
  ASSERT_EQ(Forgot.getArray("removed")->size(), 1u);
  bool OwnerUses = false;
  for (const llvm::json::Value &Name : *Forgot.getArray("usedBy"))
    OwnerUses |= Name.getAsString() == "OWNER";
  EXPECT_TRUE(OwnerUses);
  EXPECT_EQ(neverd_local_type_json(Session, "_THREAD_LIKE", nullptr), nullptr);
  EXPECT_EQ(neverd_local_types_forget(Session, R"(["_NO_SUCH"])"), nullptr);
  EXPECT_EQ(neverd_local_types_forget(Session, "{}"), nullptr);

  // The declarations stay with the project: saved, they come back with the
  // next load, read again over the PDB's types.
  auto ParsedRows =
      llvm::json::parse(takeString(neverd_type_declarations_json(Session)));
  ASSERT_TRUE(static_cast<bool>(ParsedRows))
      << llvm::toString(ParsedRows.takeError());
  llvm::json::Value Rows = std::move(*ParsedRows);
  ASSERT_TRUE(Rows.getAsArray());
  ASSERT_EQ(Rows.getAsArray()->size(), 4u);
  // A span of them reads alone, as the list says it.
  const auto declarationsOf = [&](size_t Begin, size_t End) {
    return takeString(neverd_type_declarations_range_json(Session, Begin, End));
  };
  const auto rowsText = [](const llvm::json::Array &All, size_t Begin,
                           size_t End) {
    llvm::json::Array Part;
    for (size_t At = Begin; At < End; ++At)
      Part.push_back(All[At]);
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    OS << llvm::json::Value(std::move(Part));
    return Text;
  };
  EXPECT_EQ(declarationsOf(0, 4),
            takeString(neverd_type_declarations_json(Session)));
  EXPECT_EQ(declarationsOf(1, 2), rowsText(*Rows.getAsArray(), 1, 2));
  EXPECT_EQ(declarationsOf(3, 100), rowsText(*Rows.getAsArray(), 3, 4));
  EXPECT_EQ(declarationsOf(4, 5), "[]");
  EXPECT_EQ(declarationsOf(2, 1), "[]");
  // The list keeps one origin when asked, and counts every origin's.
  llvm::json::Object Mine =
      parse(neverd_local_types_json(Session, R"({"origin":"user"})"));
  EXPECT_EQ(Mine.getArray("types")->size(), 3u);
  EXPECT_EQ(Mine.getObject("stats")->getObject("origins")->getInteger("user"),
            3);
  EXPECT_EQ(neverd_local_types_json(Session, R"({"origin":"elsewhere"})"),
            nullptr);
  ASSERT_EQ(neverd_type_declarations_save(Session), 0)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1);
  EXPECT_EQ(size("OWNER"), 16);
  EXPECT_EQ(size("HOLDER"), 0x60);
  EXPECT_EQ(size("_PACKED"), 16);
  EXPECT_EQ(neverd_local_type_json(Session, "_THREAD_LIKE", nullptr), nullptr);
  EXPECT_FALSE(parse(neverd_local_types_json(Session, nullptr))
                   .get("declarationProblems"));

  // A declaration the program's types no longer admit is left out, and
  // said so: without the PDB, HOLDER holds no _DEVICE.
  neverd_session_set_pdb_path(Session, nullptr);
  neverd_session_set_pdb_search(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1);
  llvm::json::Object Bare = parse(neverd_local_types_json(Session, nullptr));
  EXPECT_EQ(neverd_local_type_json(Session, "HOLDER", nullptr), nullptr);
  ASSERT_NE(Bare.getArray("declarationProblems"), nullptr);
  EXPECT_EQ(
      (*Bare.getArray("declarationProblems"))[0].getAsObject()->getInteger(
          "declaration"),
      1);
  // The others need no PDB: a pointer to a structure C has not seen is C.
  EXPECT_EQ(size("OWNER"), 16);
  EXPECT_EQ(size("_PACKED"), 16);

  // Prototypes reach the decompiler with the types they name, through
  // pointers too: declaring one takes the decompilation, as does a change
  // to a type it names; another type leaves it.
  const auto decompilation = [&](const char *Raw) {
    return parse(Raw).getBoolean("decompilation");
  };
  EXPECT_EQ(decompilation(neverd_local_types_declare(
                Session, "struct LONELY { int x; };", nullptr)),
            false);
  EXPECT_EQ(decompilation(neverd_local_types_declare(
                Session, "long Probe(struct OWNER *Owner);", nullptr)),
            true);
  EXPECT_EQ(decompilation(neverd_local_types_declare(
                Session, "struct OWNER { void *Thread; long Count, Spare; };",
                nullptr)),
            true);
  EXPECT_EQ(decompilation(neverd_local_types_forget(Session, R"(["LONELY"])")),
            false);
  EXPECT_EQ(decompilation(neverd_local_types_forget(Session, R"(["OWNER"])")),
            true);
}

// These checks require developer-supplied Windows kernel and PDB inputs.
// Keep the self-contained SessionCAPITest qualification independent of them.
class SessionCAPIKernelInputs : public SessionCAPITest {};

TEST_F(SessionCAPIKernelInputs, TheKernelsTypesJoinTheHeadersOfItsDrivers) {
  // ntoskrnl.exe and its PDB, as a developer points to them.
  const char *Kernel = std::getenv("NEVERD_TYPES_NTOSKRNL");
  const char *PDB = std::getenv("NEVERD_TYPES_NTKRNLMP");
  if (!Kernel || !PDB)
    GTEST_SKIP() << "set NEVERD_TYPES_NTOSKRNL and NEVERD_TYPES_NTKRNLMP to "
                    "ntoskrnl.exe and ntkrnlmp.pdb";
  neverd_session_set_pdb_path(Session, PDB);
  ASSERT_EQ(neverd_session_load(Session, Kernel), 1)
      << takeString(neverd_last_error(Session));
  auto Parsed =
      llvm::json::parse(takeString(neverd_local_types_json(Session, nullptr)));
  ASSERT_TRUE(static_cast<bool>(Parsed));
  const llvm::json::Object &List = *Parsed->getAsObject();
  EXPECT_EQ(List.getString("source"), "pdb");
  // The PDB names records only; the WDK's typedefs and prototypes join
  // them, where the PDB has no type of the name.
  const llvm::json::Array *Headers = List.getArray("headers");
  ASSERT_NE(Headers, nullptr);
  ASSERT_EQ(Headers->size(), 1u);
  const llvm::json::Object &Joined = *(*Headers)[0].getAsObject();
  EXPECT_EQ(Joined.getString("name"), "windows-kernel-x64");
  EXPECT_GT(Joined.getInteger("types").value_or(0), 3000);
  EXPECT_GT(Joined.getInteger("prototypes").value_or(0), 1500);
  // A newer WDK may contain by-value records incompatible with this kernel's
  // PDB. Those records must remain opaque; conflicts must not be hidden.
  ASSERT_NE(Joined.getArray("conflicts"), nullptr);
  for (const auto &Conflict : *Joined.getArray("conflicts")) {
    ASSERT_TRUE(Conflict.getAsString());
    const std::string Name = Conflict.getAsString()->str();
    const char *Raw = neverd_local_type_json(Session, Name.c_str(), nullptr);
    if (!Raw)
      continue; // A dependent alias of a removed record may be absent.
    auto Type = llvm::json::parse(takeString(Raw));
    ASSERT_TRUE(static_cast<bool>(Type)) << Name;
    ASSERT_NE(Type->getAsObject(), nullptr) << Name;
    EXPECT_EQ(Type->getAsObject()->getBoolean("defined"), false) << Name;
    EXPECT_EQ(Type->getAsObject()->getString("origin"), "header") << Name;
  }
  // A record the PDB has stays the PDB's.
  auto Thread = llvm::json::parse(
      takeString(neverd_local_type_json(Session, "_KTHREAD", nullptr)));
  ASSERT_TRUE(static_cast<bool>(Thread));
  EXPECT_EQ(Thread->getAsObject()->getString("origin"), "pdb");
  // Declarations may name the WDK's typedefs.
  auto Declared = llvm::json::parse(takeString(neverd_local_types_declare(
      Session,
      "typedef struct _MINE { PKTHREAD Owner; LIST_ENTRY Links; "
      "NTSTATUS Status; } MINE;",
      nullptr)));
  ASSERT_TRUE(static_cast<bool>(Declared));
  EXPECT_EQ(Declared->getAsObject()->getArray("problems")->size(), 0u);
  auto Mine = llvm::json::parse(
      takeString(neverd_local_type_json(Session, "_MINE", nullptr)));
  ASSERT_TRUE(static_cast<bool>(Mine));
  EXPECT_EQ(Mine->getAsObject()->getInteger("size"), 32);
}

TEST_F(SessionCAPIKernelInputs, KernelFunctionsDecompileWithTheirPrototypes) {
  const char *Kernel = std::getenv("NEVERD_TYPES_NTOSKRNL");
  const char *PDB = std::getenv("NEVERD_TYPES_NTKRNLMP");
  if (!Kernel || !PDB)
    GTEST_SKIP() << "set NEVERD_TYPES_NTOSKRNL and NEVERD_TYPES_NTKRNLMP to "
                    "ntoskrnl.exe and ntkrnlmp.pdb";
  neverd_session_set_pdb_path(Session, PDB);
  ASSERT_EQ(neverd_session_load(Session, Kernel), 1)
      << takeString(neverd_last_error(Session));
  const auto signature = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    if (Index < 0)
      return std::string();
    const std::string Source = takeString(
        neverd_decompile(Session, neverd_func_entry(Session, Index)));
    for (llvm::StringRef Line : llvm::split(Source, '\n'))
      if (Line.contains(std::string(Name) + "(") && Line.ends_with("{"))
        return Line.str();
    return std::string();
  };
  // The WDK's parameter names and records, where the PDB has only names.
  const std::string Create = signature("NtCreateFile");
  EXPECT_NE(Create.find("(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, "
                        "POBJECT_ATTRIBUTES ObjectAttributes, "
                        "PIO_STATUS_BLOCK IoStatusBlock"),
            std::string::npos)
      << Create;
  EXPECT_NE(Create.find("__typeof__(__builtin_choose_expr(sizeof(unsigned "
                        "long) == 4, (unsigned long)0, (uint32_t)0)) "
                        "EaLength)"),
            std::string::npos)
      << Create;
  // A pointer a C declaration returns comes back in RAX.
  const std::string Irp = signature("IoAllocateIrp");
  EXPECT_NE(Irp.find("PIRP IoAllocateIrp(CCHAR StackSize, BOOLEAN "
                     "ChargeQuota)"),
            std::string::npos)
      << Irp;
  EXPECT_NE(signature("PsCreateSystemThread")
                .find("PKSTART_ROUTINE StartRoutine, PVOID StartContext)"),
            std::string::npos);
  EXPECT_EQ(signature("IofCompleteRequest").rfind("void ", 0), 0u);
  // The linker folded PsGetThreadProcess into this, so that the PDB names
  // neither; the export it is shown under names it.
  EXPECT_NE(signature("IoThreadToProcess")
                .find("PEPROCESS IoThreadToProcess(PETHREAD Thread)"),
            std::string::npos);
  // Exported under another name than the PDB's RtlAreNamesEqual.
  const auto *KernelHeaders = neverd::types::headerLibrary(
      neverd::types::HeaderLibrary::WindowsKernelX64);
  ASSERT_NE(KernelHeaders, nullptr);
  const auto *NamesEqual = KernelHeaders->findPrototype("FsRtlAreNamesEqual");
  ASSERT_NE(NamesEqual, nullptr);
  ASSERT_EQ(NamesEqual->Params.size(), 4u);
  const auto NamesSignature = signature("FsRtlAreNamesEqual");
  EXPECT_NE(NamesSignature.find(NamesEqual->Params[0].Name + ", "),
            std::string::npos)
      << NamesSignature;
  // A system call stub reads none of the arguments its dispatcher takes from
  // the stack; its definition still takes all seven.
  EXPECT_NE(signature("ZwCreateKey").find(" Disposition) {"),
            std::string::npos);
}

TEST_F(SessionCAPIKernelInputs, KernelExportsTakeTheirPrototypesWithoutThePDB) {
  const char *Kernel = std::getenv("NEVERD_TYPES_NTOSKRNL");
  if (!Kernel)
    GTEST_SKIP() << "set NEVERD_TYPES_NTOSKRNL to ntoskrnl.exe";
  neverd_session_set_debug_info_enabled(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Kernel), 1)
      << takeString(neverd_last_error(Session));
  const int Index = neverd_func_find_by_name(Session, "NtCreateFile");
  ASSERT_GE(Index, 0);
  // The linker folded these two into one routine, which it exports under
  // both: each name finds it, whichever the list shows.
  const int Folded = neverd_func_find_by_name(Session, "ObDereferenceObject");
  ASSERT_GE(Folded, 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "ObfDereferenceObject"), Folded);
  const std::string Source =
      takeString(neverd_decompile(Session, neverd_func_entry(Session, Index)));
  EXPECT_NE(Source.find("/* neverd.prototype: windows-kernel-x64: NTSTATUS "
                        "NtCreateFile(PHANDLE FileHandle, "),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("ULONG EaLength) */"), std::string::npos) << Source;
  EXPECT_NE(Source.find("__typeof__(__builtin_choose_expr(sizeof(unsigned "
                        "long) == 4, (unsigned long)0, (uint32_t)0)) "
                        "EaLength) {"),
            std::string::npos)
      << Source;
  // ExRaiseStatus, which the kernel exports and calls, never returns: the
  // path that raises hands nothing back.
  const int Allocate = neverd_func_find_by_name(Session, "FsRtlAllocatePool");
  ASSERT_GE(Allocate, 0);
  const std::string Pool = takeString(
      neverd_decompile(Session, neverd_func_entry(Session, Allocate)));
  EXPECT_EQ(Pool.find("unknown"), std::string::npos) << Pool;
}

// A dynamically linked ELF program builds again from its whole-program C and
// runs as it did. The unit leaves out the linker's stubs for its imports
// and calls each import by its name. Before, each stub was a function of
// the unit that called a name nothing defined (`glob_10B0_3FD0`), so no such
// program linked again; and the declaration of a routine that takes a
// record its header names by a typedef alone (`glob_t`) spelled a tag,
// which beside <glob.h> names another type.
TEST_F(SessionCAPITest, ATranslatedFormatPassesWhatItsMessageNames) {
#if defined(__linux__) && defined(__x86_64__)
  // The formats are what a message catalog returns for constant messages:
  // nine doubles, of which the last goes in a stack word, and a plural pair.
  // The program built again from its unit prints what the original does.
  expectBuildsAgain(
      "catalog",
      "#include <libintl.h>\n"
      "#include <stdio.h>\n"
      "#include <string.h>\n"
      "__attribute__((noinline)) static int show(char *buf, unsigned long n,\n"
      "    double a, double b, double c, double d, double e, double f,\n"
      "    double g, double h, long k) {\n"
      "  return snprintf(buf, n, gettext(\"%.1f %.1f %.1f %.1f %.1f %.1f \"\n"
      "      \"%.1f %.1f %.1f %ld %ld\"), a, b, c, d, e, f, g, h, a, k,\n"
      "      k + 1);\n"
      "}\n"
      "__attribute__((noinline)) static int count(char *buf,\n"
      "    unsigned long n, long files) {\n"
      "  return snprintf(buf, n, ngettext(\"%ld file of %s\",\n"
      "      \"%ld files of %s\", files), files, \"seven\");\n"
      "}\n"
      "int main(int argc, char **argv) {\n"
      "  char text[128], more[64];\n"
      "  show(text, sizeof text, 1.5, 2.5, 3.5, 4.5, 5.5, 6.5, 7.5, 8.5,\n"
      "       40 + argc);\n"
      "  count(more, sizeof more, argc + 1);\n"
      "  return (int)strlen(text) + (int)strlen(more) +\n"
      "         (strcmp(text, \"1.5 2.5 3.5 4.5 5.5 6.5 7.5 8.5 1.5 41 42\")\n"
      "              ? 64 : 0);\n"
      "}\n",
      57);
#else
  GTEST_SKIP() << "builds and runs an x86-64 Linux program";
#endif
}

TEST_F(SessionCAPITest, ATailCallThroughAPointerInAnUncheckedSwitchIsMade) {
#if defined(__linux__) && defined(__x86_64__)
  // Nothing checks the switch's value, so its table is read slot by slot
  // after every other table is resolved, and only then is the code behind
  // it decoded. The jumps that end its cases are calls through the pointers
  // they read; each trapped, as a table whose proof had run out.
  expectBuildsAgain(
      "slots",
      "#include <stdlib.h>\n"
      "#include <string.h>\n"
      "struct node { unsigned char kind; long a; const char *b; };\n"
      "static int first(const char *s) { return s[0]; }\n"
      "static int last(const char *s) { return s[strlen(s) - 1]; }\n"
      "int (*on_first)(const char *) = first;\n"
      "int (*on_last)(const char *) = last;\n"
      "long (*on_number)(long) = labs;\n"
      "__attribute__((noinline)) static int pick(const struct node *n,\n"
      "                                          const char *t) {\n"
      "  switch (n->kind) {\n"
      "  case 0: return on_first(t);\n"
      "  case 1: return on_last(n->b);\n"
      "  case 2: return (int)strlen(t) + (int)n->a;\n"
      "  case 3: return on_first(n->b);\n"
      "  case 4: return (int)on_number(n->a);\n"
      "  case 5: return on_last(t) - 40;\n"
      "  default: __builtin_unreachable();\n"
      "  }\n"
      "}\n"
      "int main(int argc, char **argv) {\n"
      "  if (argc > 5) { on_first = last; on_last = first; }\n"
      "  int sum = argc;\n"
      "  for (int i = 0; i < 6; i++) {\n"
      "    struct node n = {(unsigned char)i, i * 3 - 40, \"123\"};\n"
      "    sum = sum * 3 + pick(&n, \"text\") % 97;\n"
      "  }\n"
      "  return sum & 0x7f;\n"
      "}\n",
      52);
#else
  GTEST_SKIP() << "builds and runs an x86-64 Linux program";
#endif
}

TEST_F(SessionCAPITest, ADynamicELFProgramBuildsAgainFromItsWholeProgramC) {
#if defined(__linux__) && defined(__x86_64__)
  const std::string Program = buildProgram(
      "globs", "#include <glob.h>\n"
               "#include <string.h>\n"
               "static int count(const char *pattern) {\n"
               "  glob_t found;\n"
               "  int n = -1;\n"
               "  if (glob(pattern, 0, 0, &found) == 0) {\n"
               "    n = (int)found.gl_pathc;\n"
               "    globfree(&found);\n"
               "  }\n"
               "  return n;\n"
               "}\n"
               "int main(int argc, char **argv) {\n"
               "  return count(\"/\") * 7 +\n"
               "         (int)strlen(argc > 5 ? argv[5] : \"abc\");\n"
               "}\n");
  ASSERT_FALSE(Program.empty());
  std::string Message;
  ASSERT_EQ(llvm::sys::ExecuteAndWait(Program, {Program}, std::nullopt, {}, 60,
                                      0, &Message),
            10)
      << Message;
  ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const std::string Unit =
      takeString(neverd_decompile_all(Session, Program.c_str(), 0, 0, 0));
  ASSERT_FALSE(Unit.empty()) << takeString(neverd_last_error(Session));
  EXPECT_EQ(Unit.find("neverd.not-decompiled"), std::string::npos) << Unit;
  EXPECT_EQ(Unit.find("struct glob_t"), std::string::npos) << Unit;
  const std::string Source = write("globs-again.c", Unit);
  const std::string Again = (Directory / "globs-again").string();
  ASSERT_EQ(llvm::sys::ExecuteAndWait(NEVERD_RUNTIME_FIXTURE_COMPILER,
                                      {NEVERD_RUNTIME_FIXTURE_COMPILER, "-O1",
                                       "-fno-strict-aliasing", "-w", Source,
                                       "-o", Again},
                                      std::nullopt, {}, 60, 0, &Message),
            0)
      << Message << Unit;
  EXPECT_EQ(llvm::sys::ExecuteAndWait(Again, {Again}, std::nullopt, {}, 60, 0,
                                      &Message),
            10)
      << Message << Unit;
  // A main that never returns is still the program's main. C allows its
  // declaration no function specifier, so the unit named it otherwise to
  // keep `_Noreturn`, and the program it builds had no main.
  const std::string Leaves = buildProgram(
      "leaves", "#include <stdlib.h>\n"
                "#include <string.h>\n"
                "int main(int argc, char **argv) {\n"
                "  exit(4 + (int)strlen(argc > 5 ? argv[5] : \"abc\"));\n"
                "}\n");
  ASSERT_FALSE(Leaves.empty());
  ASSERT_EQ(neverd_session_load(Session, Leaves.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const std::string LeavesUnit =
      takeString(neverd_decompile_all(Session, Leaves.c_str(), 0, 0, 0));
  ASSERT_FALSE(LeavesUnit.empty()) << takeString(neverd_last_error(Session));
  EXPECT_EQ(LeavesUnit.find("_Noreturn int32_t main"), std::string::npos)
      << LeavesUnit;
  const std::string LeavesSource = write("leaves-again.c", LeavesUnit);
  const std::string LeavesAgain = (Directory / "leaves-again").string();
  ASSERT_EQ(llvm::sys::ExecuteAndWait(NEVERD_RUNTIME_FIXTURE_COMPILER,
                                      {NEVERD_RUNTIME_FIXTURE_COMPILER, "-O1",
                                       "-fno-strict-aliasing", "-w",
                                       LeavesSource, "-o", LeavesAgain},
                                      std::nullopt, {}, 60, 0, &Message),
            0)
      << Message << LeavesUnit;
  EXPECT_EQ(llvm::sys::ExecuteAndWait(LeavesAgain, {LeavesAgain}, std::nullopt,
                                      {}, 60, 0, &Message),
            7)
      << Message << LeavesUnit;
#else
  GTEST_SKIP() << "builds and runs an x86-64 Linux program";
#endif
}

TEST_F(SessionCAPITest, WholeProgramsHoldTheRecordsTheirLocalTypesDefine) {
  // Decompiling the whole program the session holds reads it as each
  // function's decompilation does: with the program's local types.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  const auto load = [&](const char *Name) {
    std::ifstream Input(Fixtures / (std::string(Name) + ".exe"),
                        std::ios::binary);
    const std::string Exe =
        write(std::string(Name) + ".exe",
              std::string(std::istreambuf_iterator<char>(Input), {}));
    neverd_session_set_pdb_path(
        Session, (Fixtures / (std::string(Name) + ".pdb")).string().c_str());
    EXPECT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
        << takeString(neverd_last_error(Session));
    return Exe;
  };
  const std::string Exe = load("local_types");
  for (int Llvm : {0, 1}) {
    const std::string Program =
        takeString(neverd_decompile_all(Session, Exe.c_str(), Llvm, 0, 0));
    EXPECT_NE(Program.find("struct _DEVICE\n{"), std::string::npos)
        << Program << takeString(neverd_last_error(Session));
    EXPECT_NE(Program.find("Device->Size"), std::string::npos);
    EXPECT_NE(Program.find("Packed->Count"), std::string::npos);
  }
  // A Rust spelling of the whole program defines the types as Rust does.
  const std::string Rust = load("rust_types");
  const std::string Program = takeString(
      neverd_decompile_all_ex(Session, Rust.c_str(), NEVERD_OUTPUT_RUST, 0, 0));
  EXPECT_NE(Program.find("pub union _DPC_0 {"), std::string::npos)
      << Program << takeString(neverd_last_error(Session));
  EXPECT_NE(Program.find("(*Dpc).Anonymous.TargetInfoAsUlong"),
            std::string::npos);
}

TEST_F(SessionCAPITest, FunctionsHoldTheRecordsTheirPDBTypes) {
  // A function its PDB types reads its records' members as the local types
  // name them, and its unit defines those records.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "local_types.exe", std::ios::binary);
  const std::string Exe =
      write("local_types.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  neverd_session_set_pdb_path(Session,
                              (Fixtures / "local_types.pdb").string().c_str());
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto decompile = [&] {
    const int Index = neverd_func_find_by_name(Session, "use");
    EXPECT_GE(Index, 0);
    return Index < 0 ? std::string()
                     : takeString(neverd_decompile(
                           Session, neverd_func_entry(Session, Index)));
  };
  const std::string Use = decompile();
  const size_t Includes = Use.find("#include <stdint.h>");
  const size_t Device = Use.find("struct _DEVICE\n{");
  ASSERT_NE(Device, std::string::npos) << Use;
  EXPECT_LT(Includes, Device);
  // What the record holds by value is defined too, a union as one.
  EXPECT_NE(Use.find("union _LARGE_INTEGER\n{"), std::string::npos);
  EXPECT_NE(Use.find("Device->Size"), std::string::npos) << Use;
  EXPECT_NE(Use.find("Packed->Count"), std::string::npos);
  // The library's members name the four bytes of a flag union in place,
  // which the PDB's leave unnamed.
  EXPECT_NE(Use.find("Thread->MiscFlags"), std::string::npos);
  // The enumeration Microsoft x64 passes fifth, on the stack, as wide as its
  // underlying int.
  EXPECT_NE(Use.find("_USES_FORWARD* Forward, _SIGNED_KIND Kind) {"),
            std::string::npos)
      << Use;
  // LLVM-C defines them too, and declares the typedefs its signature
  // spells, the enumeration's after its definition.
  const auto llvm = [&] {
    const int Index = neverd_func_find_by_name(Session, "use");
    return Index < 0 ? std::string()
                     : takeString(neverd_decompile_llvm(
                           Session, neverd_func_entry(Session, Index)));
  };
  const std::string Llvm = llvm();
  const size_t Typedef = Llvm.find("typedef struct _DEVICE _DEVICE;");
  ASSERT_NE(Typedef, std::string::npos) << Llvm;
  EXPECT_LT(Typedef, Llvm.find("struct _DEVICE\n{"));
  const size_t Kind = Llvm.find("enum _SIGNED_KIND\n{");
  ASSERT_NE(Kind, std::string::npos);
  EXPECT_LT(Kind, Llvm.find("typedef enum _SIGNED_KIND _SIGNED_KIND;"));
  EXPECT_NE(Llvm.find("_PACKED* Packed, _USES_FORWARD* Forward, "
                      "_SIGNED_KIND Kind) {"),
            std::string::npos);
  // It names the members of each record a parameter points to.
  EXPECT_NE(Llvm.find("Device->Size"), std::string::npos);
  EXPECT_NE(Llvm.find("Thread->MiscFlags"), std::string::npos);
  EXPECT_NE(Llvm.find("Packed->Count"), std::string::npos);

  // A member the user renames reads by its new name.
  const std::string Renamed = takeString(neverd_local_types_declare(
      Session,
      "#pragma pack(push, 1)\n"
      "struct _PACKED { UCHAR Tag; ULONG Value; USHORT Items; };\n"
      "#pragma pack(pop)\n",
      R"({"language":"c"})"));
  EXPECT_NE(Renamed.find("\"decompilation\":true"), std::string::npos)
      << Renamed << takeString(neverd_last_error(Session));
  const std::string After = decompile();
  EXPECT_NE(After.find("Packed->Items"), std::string::npos) << After;
  EXPECT_EQ(After.find("Packed->Count"), std::string::npos);
  const std::string LlvmAfter = llvm();
  EXPECT_NE(LlvmAfter.find("Packed->Items"), std::string::npos) << LlvmAfter;
  EXPECT_NE(LlvmAfter.find("uint16_t Items;"), std::string::npos);
}

TEST_F(SessionCAPITest, CodeNamesValuesByTheEnumeratorsTheUserNames) {
  // A member of an enumeration compares with and takes the enumerators the
  // program's types name, as the user renames them.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "renames.exe", std::ios::binary);
  const std::string Exe = write(
      "renames.exe", std::string(std::istreambuf_iterator<char>(Input), {}));
  neverd_session_set_pdb_path(Session,
                              (Fixtures / "renames.pdb").string().c_str());
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto decompile = [&](const char *Name, bool Llvm) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    if (Index < 0)
      return std::string();
    const neverd_va_t Entry = neverd_func_entry(Session, Index);
    return takeString(Llvm ? neverd_decompile_llvm(Session, Entry)
                           : neverd_decompile(Session, Entry));
  };
  for (bool Llvm : {false, true}) {
    const std::string IsOn = decompile("is_on", Llvm);
    EXPECT_NE(IsOn.find("Device->State"), std::string::npos) << IsOn;
    EXPECT_NE(IsOn.find(" PowerOn)"), std::string::npos) << IsOn;
    EXPECT_NE(IsOn.find("Device->Size"), std::string::npos);
    const std::string Sleep = decompile("sleep_device", Llvm);
    EXPECT_NE(Sleep.find("Device->State = PowerSleep;"), std::string::npos)
        << Sleep;
  }

  const std::string Renamed = takeString(neverd_local_types_declare(
      Session,
      "typedef enum _POWER_STATE { Off, On, Asleep } POWER_STATE;\n"
      "struct _DEVICE_STATE { unsigned short Type; unsigned short Length; "
      "POWER_STATE State; };\n",
      R"({"language":"c"})"));
  EXPECT_NE(Renamed.find("\"decompilation\":true"), std::string::npos)
      << Renamed << takeString(neverd_last_error(Session));
  for (bool Llvm : {false, true}) {
    const std::string IsOn = decompile("is_on", Llvm);
    EXPECT_NE(IsOn.find(" On)"), std::string::npos) << IsOn;
    EXPECT_EQ(IsOn.find("PowerOn"), std::string::npos);
    EXPECT_NE(IsOn.find("Device->Length"), std::string::npos);
    // The unit defines the enumeration as the user named it; HighC, which
    // spells its type by its tag, declares that name too.
    EXPECT_NE(IsOn.find("    On = 1,"), std::string::npos);
    if (!Llvm)
      EXPECT_NE(IsOn.find("typedef enum _POWER_STATE _POWER_STATE;"),
                std::string::npos);
    const std::string Sleep = decompile("sleep_device", Llvm);
    EXPECT_NE(Sleep.find("Device->State = Asleep;"), std::string::npos)
        << Sleep;
  }
}

TEST_F(SessionCAPITest, ObjectsTakeTheirLocalTypesFromTheirDWARF) {
  // A relocatable object's DWARF gives its local types, which its code
  // reads members of by name: the DWARF reader resolves the object's
  // relocations whenever it reads a value, for as long as the session
  // keeps the types.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "dwarf_types.gcc.o", std::ios::binary);
  const std::string Object =
      write("dwarf_types.gcc.o",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Object.c_str()), 1)
      << takeString(neverd_last_error(Session));
  auto Parsed =
      llvm::json::parse(takeString(neverd_local_types_json(Session, nullptr)));
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  const llvm::json::Object *Root = Parsed->getAsObject();
  ASSERT_TRUE(Root);
  EXPECT_EQ(Root->getString("source"), "dwarf");
  EXPECT_EQ(Root->getString("dataModel"), "LP64");
  // The DWARF's types, and glibc's where the object has none of the name:
  // a Linux object joins the headers of its C library.
  std::set<std::string> Names;
  if (const llvm::json::Array *Types = Root->getArray("types"))
    for (const llvm::json::Value &Type : *Types)
      if (const llvm::json::Object *Entry = Type.getAsObject())
        if (std::optional<llvm::StringRef> Name = Entry->getString("name");
            Name && Entry->getString("origin") == "dwarf")
          Names.insert(Name->str());
  for (const char *Name : {"device", "flags", "value", "pair_t", "color",
                           "mode_t_", "packed", "forward_only"})
    EXPECT_TRUE(Names.count(Name)) << Name;
  const llvm::json::Array *Headers = Root->getArray("headers");
  ASSERT_TRUE(Headers && Headers->size() == 1u);
  EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"), "linux-x64");

  // GCC packs the bit-fields after kind, into the bytes of their types'
  // units that hold them, and tail follows them.
  const std::string Source = takeString(neverd_local_types_source(
      Session, R"({"language":"c","types":["flags"],"asserts":true})"));
  EXPECT_NE(Source.find("uint32_t ready : 1;"), std::string::npos) << Source;
  EXPECT_EQ(Source.find(" : 0;"), std::string::npos) << Source;
  EXPECT_NE(Source.find("offsetof(struct flags, tail) == 0x8"),
            std::string::npos)
      << Source;

  // HighC reads the members by name and defines the records it reads them
  // of.
  const int Index = neverd_func_find_by_name(Session, "use");
  ASSERT_GE(Index, 0);
  const uint64_t UseEntry = neverd_func_entry(Session, Index);
  const std::string Use = takeString(neverd_decompile(Session, UseEntry));
  EXPECT_NE(Use.find("int32_t use(device* d, packed* p,"), std::string::npos)
      << Use;
  EXPECT_NE(Use.find("d->size"), std::string::npos) << Use;
  EXPECT_NE(Use.find("p->count"), std::string::npos) << Use;
  EXPECT_NE(Use.find("struct device\n{"), std::string::npos) << Use;
  EXPECT_NE(Use.find("struct packed\n{"), std::string::npos) << Use;
  // So does LLVM-C, though use sits at address zero, as an object's first
  // function does.
  EXPECT_EQ(UseEntry, 0u);
  const std::string LLVMC =
      takeString(neverd_decompile_llvm(Session, UseEntry));
  EXPECT_NE(LLVMC.find("use(device* d, packed* p, aligned* a, tail* t, "
                       "uses_forward* f)"),
            std::string::npos)
      << LLVMC;
}

TEST_F(SessionCAPITest, ThirtyTwoBitLinuxObjectsLayRecordsOutAsGCCDoes) {
  // GCC's i386 code packs bit-fields as on any System V target and aligns
  // long long and double to four, which a 32-bit data model alone, read as
  // Microsoft's, does not say: the session takes the record ABI from the
  // object's platform and architecture.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "dwarf_types.gcc32.o", std::ios::binary);
  const std::string Object =
      write("dwarf_types.gcc32.o",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Object.c_str()), 1)
      << takeString(neverd_last_error(Session));
  auto Parsed =
      llvm::json::parse(takeString(neverd_local_types_json(Session, nullptr)));
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  const llvm::json::Object *Root = Parsed->getAsObject();
  ASSERT_TRUE(Root);
  EXPECT_EQ(Root->getString("source"), "dwarf");
  EXPECT_EQ(Root->getString("dataModel"), "ILP32");
  EXPECT_EQ(Root->getString("recordABI"), "i386-sysv");

  // The records render as GCC laid them out, with nothing to make GNU's
  // compilers lay them out as Microsoft's: flags' bit-fields share kind's
  // unit, and device's eight-byte union aligns to four, which a pack of four
  // keeps where other compilers align it to eight.
  const std::string Source = takeString(neverd_local_types_source(
      Session,
      R"({"language":"c","types":["flags","device"],"asserts":true})"));
  for (const char *Expected :
       {"sizeof(struct flags) == 0xC", "offsetof(struct flags, tail) == 0x8",
        "offsetof(struct device, time) == 0x1C",
        "packed to 4 as the i386 System V ABI aligns its eight-byte scalars",
        "sizeof(struct device) == 0x54"})
    EXPECT_NE(Source.find(Expected), std::string::npos) << Expected << Source;
  for (const char *Unexpected :
       {"NEVERD_MS_STRUCT", "NEVERD_ALIGN8 ", "#pragma pack(push, 1)"})
    EXPECT_EQ(Source.find(Unexpected), std::string::npos)
        << Unexpected << Source;

  // A declaration lays out as the program's records do.
  const auto parse = [&](const char *Raw) {
    auto Parsed = llvm::json::parse(takeString(Raw));
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << takeString(neverd_last_error(Session));
    return Parsed && Parsed->getAsObject() ? *Parsed->getAsObject()
                                           : llvm::json::Object();
  };
  const llvm::json::Object Declared = parse(neverd_local_types_declare(
      Session, "struct sample { char c; long long q; double d; };", nullptr));
  EXPECT_EQ(Declared.getArray("problems")->size(), 0u);
  EXPECT_EQ(parse(neverd_local_type_json(Session, "sample", nullptr))
                .getInteger("size"),
            20);
  // Its wchar_t is four bytes and its long double the x87's twelve, which
  // align to four.
  const llvm::json::Object Wide = parse(neverd_local_types_declare(
      Session, "struct wide { wchar_t w; char c; long double ld; char e; };",
      nullptr));
  EXPECT_EQ(Wide.getArray("problems")->size(), 0u);
  EXPECT_EQ(parse(neverd_local_type_json(Session, "wide", nullptr))
                .getInteger("size"),
            24);
}

TEST_F(SessionCAPITest, MinGWProgramsKeepTheX87LongDouble) {
  // A Windows program's own DWARF is MinGW's, whose compilers lay
  // Microsoft's records out with the x87's long double: sixteen bytes on
  // x64, and on x86 twelve that align to four where a double aligns to
  // eight.  clang-cl's DWARF names a long double that is a double, which
  // keeps Microsoft's ABI.  Each joins the Windows libraries.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  struct Case {
    const char *File;
    const char *ABI;
    const char *DataModel;
    int64_t Size;
    int64_t LongDouble;
    int64_t LongDoubleBytes;
    int64_t Double;
    const char *Library;
  };
  for (const Case &Program : {Case{"mingw_types.x64.exe", "mingw-x64", "LLP64",
                                   64, 16, 16, 32, "windows-user-x64"},
                              Case{"mingw_types.x86.exe", "mingw-x86", "ILP32",
                                   40, 4, 12, 16, "windows-user-x86"},
                              Case{"mingw_types.msvc.exe", "microsoft", "LLP64",
                                   40, 8, 8, 16, "windows-user-x64"}}) {
    SCOPED_TRACE(Program.File);
    neverd_session_destroy(Session);
    Session = neverd_session_create();
    std::ifstream Input(Fixtures / Program.File, std::ios::binary);
    const std::string Image = write(
        Program.File, std::string(std::istreambuf_iterator<char>(Input), {}));
    ASSERT_EQ(neverd_session_load(Session, Image.c_str()), 1)
        << takeString(neverd_last_error(Session));
    auto Parsed = llvm::json::parse(
        takeString(neverd_local_types_json(Session, nullptr)));
    ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
    const llvm::json::Object *Root = Parsed->getAsObject();
    ASSERT_TRUE(Root);
    EXPECT_EQ(Root->getString("source"), "dwarf");
    EXPECT_EQ(Root->getString("dataModel"), Program.DataModel);
    EXPECT_EQ(Root->getString("recordABI"), Program.ABI);
    bool Joined = false;
    if (const llvm::json::Array *Headers = Root->getArray("headers"))
      for (const llvm::json::Value &Header : *Headers)
        if (const llvm::json::Object *Entry = Header.getAsObject())
          Joined |= Entry->getString("name") == Program.Library &&
                    !Entry->get("error");
    EXPECT_TRUE(Joined) << llvm::formatv("{0:2}", *Parsed).str();

    // In the program's own keywords: the portable spelling of a long double
    // of eight bytes is a double.
    auto Sample = llvm::json::parse(takeString(neverd_local_type_json(
        Session, "sample", R"({"spelling":"keywords"})")));
    ASSERT_TRUE(bool(Sample)) << takeString(neverd_last_error(Session));
    const llvm::json::Object *Record = Sample->getAsObject();
    ASSERT_TRUE(Record);
    EXPECT_EQ(Record->getInteger("size"), Program.Size);
    std::map<std::string, int64_t> Offsets, Sizes;
    std::string LongDoubleType;
    if (const llvm::json::Array *Members = Record->getArray("members"))
      for (const llvm::json::Value &Member : *Members)
        if (const llvm::json::Object *Field = Member.getAsObject()) {
          const std::string Name = Field->getString("name").value_or("").str();
          Offsets[Name] = Field->getInteger("offset").value_or(-1);
          Sizes[Name] = Field->getInteger("size").value_or(-1);
          if (Name == "ld")
            LongDoubleType = Field->getString("type").value_or("").str();
        }
    EXPECT_EQ(Offsets["ld"], Program.LongDouble);
    EXPECT_EQ(Offsets["d"], Program.Double);
    // The member is the long double, not its bytes.
    EXPECT_EQ(LongDoubleType, "long double");
    EXPECT_EQ(Sizes["ld"], Program.LongDoubleBytes);
  }
}

TEST_F(SessionCAPITest, TheCLibrarysTypesComeFromTheSystemsHeaders) {
  // dwarf_libc's record holds glibc's FILE, struct stat and sigset_t,
  // which its DWARF describes beside its own limits_t: its C header takes
  // glibc's from glibc's headers where the compiler has them, and defines
  // them only elsewhere.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  for (const char *File : {"dwarf_libc.x64.o", "dwarf_libc.x86.o"}) {
    SCOPED_TRACE(File);
    neverd_session_destroy(Session);
    Session = neverd_session_create();
    std::ifstream Input(Fixtures / File, std::ios::binary);
    const std::string Object =
        write(File, std::string(std::istreambuf_iterator<char>(Input), {}));
    ASSERT_EQ(neverd_session_load(Session, Object.c_str()), 1)
        << takeString(neverd_last_error(Session));
    const std::string Source = takeString(neverd_local_types_source(
        Session, R"({"language":"c","types":["record"],"asserts":true})"));
    for (const char *Expected :
         {"#define NEVERD_LIBC_FROM_SYSTEM 1\n", "#include <stdio.h>\n",
          "typedef struct limits_t limits_t;\n", "    limits_t limits;",
          "    FILE *log;"})
      EXPECT_NE(Source.find(Expected), std::string::npos) << Expected << "\n"
                                                          << Source;
    const size_t Branch = Source.find("#if defined(NEVERD_LIBC_FROM_SYSTEM)\n");
    const size_t Fallback = Source.find("#else\n", Branch);
    const size_t End = Source.find("#endif\n", Fallback);
    ASSERT_NE(End, std::string::npos) << Source;
    const size_t Stat = Source.find("\nstruct stat\n");
    EXPECT_GT(Stat, Fallback);
    EXPECT_LT(Stat, End);
    EXPECT_GT(Source.find("\nstruct limits_t\n"), End);
    EXPECT_GT(Source.find("\nstruct record\n"), End);
    // i386's records keep its alignment of eight-byte scalars elsewhere.
    if (llvm::StringRef(File).contains("x86"))
      EXPECT_NE(Source.find("#pragma pack(push, 4)\nstruct stat\n"),
                std::string::npos)
          << Source;
    // Asked for none, the header defines every type itself.
    const std::string Own = takeString(neverd_local_types_source(
        Session,
        R"({"language":"c","types":["record"],"systemLibrary":false})"));
    EXPECT_EQ(Own.find("NEVERD_LIBC_FROM_SYSTEM"), std::string::npos) << Own;
    EXPECT_NE(Own.find("\nstruct stat\n"), std::string::npos) << Own;
  }
}

TEST_F(SessionCAPITest, LibSystemsTypesComeFromApplesHeaders) {
  // A macOS program joins libSystem's library, whose types its C header
  // takes from Apple's headers where the compiler targets macOS.
  std::ifstream Input(std::filesystem::path(__FILE__).parent_path() / "safety" /
                          "fixtures" / "binaries" / "safety_cases_macho_arm64",
                      std::ios::binary);
  const std::string Program =
      write("safety_cases_macho_arm64",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const std::string Source = takeString(neverd_local_types_source(
      Session, R"({"language":"c","types":["stat"],"asserts":true})"));
  for (const char *Expected :
       {"#if !defined(NEVERD_OWN_LIBC_TYPES) && defined(__APPLE__) && \\\n"
        "    defined(__aarch64__) && !defined(__ILP32__)\n",
        "#include <TargetConditionals.h>\n",
        "#if defined(TARGET_OS_OSX) && TARGET_OS_OSX\n",
        "#define NEVERD_LIBC_FROM_SYSTEM 1\n",
        "#if defined(NEVERD_LIBC_FROM_SYSTEM)\n#include <"})
    EXPECT_NE(Source.find(Expected), std::string::npos) << Expected << "\n"
                                                        << Source;
  // libSystem's headers need no feature macro of the program's.
  EXPECT_EQ(Source.find("_GNU_SOURCE"), std::string::npos) << Source;
}

TEST_F(SessionCAPITest, DefaultHeadersKeepSessionEditsPrivate) {
  const auto Fixture = std::filesystem::path(__FILE__).parent_path() / "types" /
                       "fixtures" / "linux_libc_calls_x64";
  const std::string Program = (Directory / "libc-headers.elf").string();
  ASSERT_TRUE(std::filesystem::copy_file(Fixture, Program));
  ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1);
  const std::string Header =
      takeString(neverd_local_type_json(Session, "FILE", nullptr));
  ASSERT_FALSE(Header.empty());
  EXPECT_FALSE(
      takeString(neverd_local_types_forget(Session, R"(["FILE"])")).empty());
  EXPECT_FALSE(takeString(neverd_local_types_declare(
                              Session, "typedef int SessionOnly;", nullptr))
                   .empty());

  std::unique_ptr<void, decltype(&neverd_session_destroy)> Other(
      neverd_session_create(), &neverd_session_destroy);
  ASSERT_NE(Other.get(), nullptr);
  ASSERT_EQ(neverd_session_load(Other.get(), Program.c_str()), 1);
  EXPECT_EQ(takeString(neverd_local_type_json(Other.get(), "FILE", nullptr)),
            Header);
  EXPECT_EQ(neverd_local_type_json(Other.get(), "SessionOnly", nullptr),
            nullptr);
  EXPECT_EQ(neverd_local_type_json(Session, "FILE", nullptr), nullptr);
  EXPECT_FALSE(
      takeString(neverd_local_type_json(Session, "SessionOnly", nullptr))
          .empty());
}

TEST_F(SessionCAPITest, TypeLibrariesAreChosenAndKeptWithTheProject) {
  // A glibc program joins glibc's library; the user may leave it out and
  // join musl's instead, which libraries.json keeps for the next session.
  std::ifstream Input(std::filesystem::path(__FILE__).parent_path() / "types" /
                          "fixtures" / "linux_libc_calls_x64",
                      std::ios::binary);
  const std::string Program =
      write("linux_libc_calls_x64",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto libraries = [&](const char *Raw) {
    auto Parsed = llvm::json::parse(takeString(Raw));
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << takeString(neverd_last_error(Session));
    std::map<std::string, llvm::json::Object> Rows;
    if (Parsed && Parsed->getAsObject())
      if (const llvm::json::Array *List =
              Parsed->getAsObject()->getArray("libraries"))
        for (const llvm::json::Value &Row : *List)
          if (const llvm::json::Object *Object = Row.getAsObject())
            Rows[Object->getString("name").value_or("").str()] = *Object;
    return Rows;
  };
  auto Rows = libraries(neverd_type_libraries_json(Session));
  ASSERT_TRUE(Rows.count("linux-x64"));
  EXPECT_EQ(Rows["linux-x64"].getBoolean("image"), true);
  EXPECT_EQ(Rows["linux-x64"].getBoolean("joined"), true);
  EXPECT_GT(Rows["linux-x64"].getInteger("types").value_or(0), 500);
  EXPECT_EQ(Rows["musl-x64"].getBoolean("compatible"), true);
  EXPECT_EQ(Rows["musl-x64"].getBoolean("joined"), false);
  EXPECT_EQ(Rows["windows-user-x64"].getBoolean("compatible"), false);

  // What the program may not join, or not leave out, fails and changes
  // nothing.
  for (const char *Wrong :
       {R"({"added":["windows-user-x64"]})", R"({"added":["linux-x64"]})",
        R"({"removed":["musl-x64"]})", R"({"added":["no-such-library"]})",
        R"({"added":"musl-x64"})"}) {
    EXPECT_EQ(neverd_type_libraries_set(Session, Wrong), nullptr) << Wrong;
    EXPECT_FALSE(takeString(neverd_last_error(Session)).empty()) << Wrong;
  }

  Rows = libraries(neverd_type_libraries_set(
      Session, R"({"added":["musl-x64"],"removed":["linux-x64"]})"));
  ASSERT_EQ(neverd_type_libraries_save(Session), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(Rows["linux-x64"].getBoolean("joined"), false);
  EXPECT_EQ(Rows["musl-x64"].getBoolean("joined"), true);
  // The header takes musl's types from musl's headers now, and none of
  // glibc's.
  const std::string Source = takeString(neverd_local_types_source(
      Session, R"({"language":"c","types":["FILE"]})"));
  EXPECT_NE(Source.find("musl's headers declare"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("defined(__GLIBC__) && !defined(__UCLIBC__)"),
            std::string::npos)
      << Source;

  // The project keeps the choice, which the next session reads.
  const auto Kept =
      std::filesystem::path(Program + ".neverd") / "libraries.json";
  ASSERT_TRUE(std::filesystem::exists(Kept));
  neverd_session_destroy(Session);
  Session = neverd_session_create();
  ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1);
  Rows = libraries(neverd_type_libraries_json(Session));
  EXPECT_EQ(Rows["musl-x64"].getBoolean("joined"), true);
  EXPECT_EQ(Rows["linux-x64"].getBoolean("joined"), false);

  // Left with none, the header defines every type itself.
  libraries(neverd_type_libraries_set(Session, R"({"removed":["linux-x64"]})"));
  const std::string Alone =
      takeString(neverd_local_types_source(Session, R"({"language":"c"})"));
  EXPECT_EQ(Alone.find("NEVERD_LIBC_FROM_SYSTEM"), std::string::npos) << Alone;

  // A libraries.json edited by hand to add a library laid out otherwise
  // joins nothing of it and says why; the libraries joined are listed
  // first, in the order they join.
  {
    std::ofstream Edited(Kept, std::ios::trunc);
    Edited << R"({"added":["musl-x64","windows-user-x64","musl-x64"],)"
              R"("removed":["linux-x64"]})";
  }
  ASSERT_EQ(neverd_type_libraries_load(Session), 0)
      << takeString(neverd_last_error(Session));
  auto Listed =
      llvm::json::parse(takeString(neverd_type_libraries_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Listed));
  const llvm::json::Array *List = Listed->getAsObject()->getArray("libraries");
  ASSERT_TRUE(List && List->size() > 2);
  const llvm::json::Object &Musl = *(*List)[0].getAsObject();
  const llvm::json::Object &Windows = *(*List)[1].getAsObject();
  EXPECT_EQ(Musl.getString("name"), "musl-x64");
  EXPECT_GT(Musl.getInteger("types").value_or(0), 100);
  EXPECT_EQ(Windows.getString("name"), "windows-user-x64");
  EXPECT_EQ(Windows.getBoolean("joined"), true);
  EXPECT_EQ(Windows.getBoolean("compatible"), false);
  EXPECT_NE(Windows.getString("error").value_or("").find("lay out otherwise"),
            llvm::StringRef::npos);
  EXPECT_EQ((*List)[2].getAsObject()->getBoolean("joined"), false);
}

TEST_F(SessionCAPITest, AppleARMProgramsKeepALongDoubleThatIsADouble) {
  // Apple's 64-bit ARM lays records out as the Itanium ABI does, with a long
  // double that is a double, which the 64-bit System V targets' is not.
  std::ifstream Input(std::filesystem::path(__FILE__).parent_path() / "safety" /
                          "fixtures" / "binaries" / "safety_cases_macho_arm64",
                      std::ios::binary);
  const std::string Program =
      write("safety_cases_macho_arm64",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1)
      << takeString(neverd_last_error(Session));
  auto Parsed =
      llvm::json::parse(takeString(neverd_local_types_json(Session, nullptr)));
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  EXPECT_EQ(Parsed->getAsObject()->getString("recordABI"), "apple-arm64");
  auto Declared = llvm::json::parse(takeString(neverd_local_types_declare(
      Session, "struct apple { char c; long double d; };", nullptr)));
  ASSERT_TRUE(bool(Declared)) << takeString(neverd_last_error(Session));
  EXPECT_EQ(Declared->getAsObject()->getArray("problems")->size(), 0u);
  auto Apple = llvm::json::parse(
      takeString(neverd_local_type_json(Session, "apple", nullptr)));
  ASSERT_TRUE(bool(Apple));
  EXPECT_EQ(Apple->getAsObject()->getInteger("size"), 16);
}

TEST_F(SessionCAPITest, ARMObjectsTakeTheLongDoubleAndWideCharOfTheirABI) {
  // 32-bit ARM's long double is a double and its wchar_t four bytes, which
  // its data model does not say: the session takes them from the object's
  // record ABI, the AAPCS.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "dwarf_types.arm32.o", std::ios::binary);
  const std::string Object =
      write("dwarf_types.arm32.o",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Object.c_str()), 1)
      << takeString(neverd_last_error(Session));
  auto Parsed =
      llvm::json::parse(takeString(neverd_local_types_json(Session, nullptr)));
  ASSERT_TRUE(bool(Parsed)) << llvm::toString(Parsed.takeError());
  const llvm::json::Object *Root = Parsed->getAsObject();
  ASSERT_TRUE(Root);
  EXPECT_EQ(Root->getString("source"), "dwarf");
  EXPECT_EQ(Root->getString("dataModel"), "ILP32");
  EXPECT_EQ(Root->getString("recordABI"), "aapcs32");

  // device's long double keeps the name DWARF gives it, as wide as a double,
  // where Clang laid it.
  const std::string Source = takeString(neverd_local_types_source(
      Session, R"({"language":"c","types":["device"],"asserts":true,)"
               R"("spelling":"keywords"})"));
  for (const char *Expected :
       {"long double precise;", "offsetof(struct device, time) == 0x20",
        "offsetof(struct device, precise) == 0x50",
        "sizeof(struct device) == 0x60"})
    EXPECT_NE(Source.find(Expected), std::string::npos) << Expected << Source;

  // A declaration lays out as the program's records do.
  const auto parse = [&](const char *Raw) {
    auto Parsed = llvm::json::parse(takeString(Raw));
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << takeString(neverd_last_error(Session));
    return Parsed && Parsed->getAsObject() ? *Parsed->getAsObject()
                                           : llvm::json::Object();
  };
  const llvm::json::Object Declared = parse(neverd_local_types_declare(
      Session, "struct wide { wchar_t w; char c; long double ld; char e; };",
      nullptr));
  EXPECT_EQ(Declared.getArray("problems")->size(), 0u);
  const std::string Wide = takeString(neverd_local_types_source(
      Session, R"({"language":"c","types":["wide"],"asserts":true})"));
  for (const char *Expected :
       {"offsetof(struct wide, c) == 0x4", "offsetof(struct wide, ld) == 0x8",
        "offsetof(struct wide, e) == 0x10", "sizeof(struct wide) == 0x18"})
    EXPECT_NE(Wide.find(Expected), std::string::npos) << Expected << Wide;
}

TEST_F(SessionCAPITest, CodeReadsTheUnionAlternativeOfItsAccess) {
  // A union's alternatives are as wide as one another; the code reads and
  // writes the one its access's class names, as the source does.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "dwarf_unions.gcc.o", std::ios::binary);
  const std::string Object =
      write("dwarf_unions.gcc.o",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Object.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto entry = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? uint64_t(0) : neverd_func_entry(Session, Index);
  };
  for (const auto &[Name, Expected] :
       std::vector<std::pair<const char *, const char *>>{
           {"get_i", "return v->i;"},
           {"get_d", "return v->d;"},
           {"set_i", "v->i = x;"},
           {"set_d", "v->d = x;"},
           {"held_i", "return h->v.i;"}}) {
    const std::string Code = takeString(neverd_decompile(Session, entry(Name)));
    EXPECT_NE(Code.find(Expected), std::string::npos) << Name << "\n" << Code;
  }
  // LLVM-C, which holds a double in a vector register, reads and writes the
  // integer alternative its loads and stores hold.
  EXPECT_NE(takeString(neverd_decompile_llvm(Session, entry("get_i")))
                .find("return v->i;"),
            std::string::npos);
  EXPECT_NE(takeString(neverd_decompile_llvm(Session, entry("held_i")))
                .find("return h->v.i;"),
            std::string::npos);
  EXPECT_NE(takeString(neverd_decompile_llvm(Session, entry("set_i")))
                .find("v->i = x;"),
            std::string::npos);
}

TEST_F(SessionCAPITest, CodeReadsTheRecordsItsMembersReach) {
  // first_child reads l->head->child, a node no type of its own names, and
  // sum_list walks nodes from l->head: HighC asks the local types for the
  // records it reads members of as it renders, and the unit defines them.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "dwarf_chains.gcc.o", std::ios::binary);
  const std::string Object =
      write("dwarf_chains.gcc.o",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Object.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto decompile = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? std::string()
                     : takeString(neverd_decompile(
                           Session, neverd_func_entry(Session, Index)));
  };
  const std::string First = decompile("first_child");
  EXPECT_NE(First.find("->child"), std::string::npos) << First;
  EXPECT_NE(First.find("->value"), std::string::npos) << First;
  EXPECT_NE(First.find("struct node\n{"), std::string::npos) << First;
  const std::string Sum = decompile("sum_list");
  EXPECT_NE(Sum.find("->next"), std::string::npos) << Sum;
  EXPECT_NE(Sum.find("->value"), std::string::npos) << Sum;
  EXPECT_EQ(Sum.find("+ 0x10)"), std::string::npos) << Sum;
}

TEST_F(SessionCAPITest, LocalTypesFitWhatTheCodeDoesThroughAPointer) {
  // use() reads Device->Size through rcx: of the program's records only a
  // _DEVICE holds a member of that width there.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "local_types.exe", std::ios::binary);
  const std::string Exe =
      write("local_types.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  neverd_session_set_pdb_path(Session,
                              (Fixtures / "local_types.pdb").string().c_str());
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto parse = [&](const char *Raw) {
    auto Parsed = llvm::json::parse(takeString(Raw));
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << takeString(neverd_last_error(Session));
    return Parsed && Parsed->getAsObject() ? *Parsed->getAsObject()
                                           : llvm::json::Object();
  };
  const int Index = neverd_func_find_by_name(Session, "use");
  ASSERT_GE(Index, 0);
  const neverd_va_t Use = neverd_func_entry(Session, Index);
  auto Rows =
      llvm::json::parse(takeString(neverd_disasm_json(Session, Use, 16)));
  ASSERT_TRUE(static_cast<bool>(Rows) && Rows->getAsArray());
  std::optional<std::string> Read;
  for (const llvm::json::Value &Row : *Rows->getAsArray())
    if (const llvm::json::Object *Object = Row.getAsObject();
        Object && Object->getString("op_str").value_or("").contains("rcx + 2]"))
      Read = Object->getString("addr")->str();
  ASSERT_TRUE(Read);

  const std::string Request = llvm::formatv(R"({{"function":"{0:x}",)"
                                            R"("target":{{"address":"{1}"},)"
                                            R"("limit":3})",
                                            Use, *Read)
                                  .str();
  llvm::json::Object Fit =
      parse(neverd_local_types_fit_json(Session, Request.c_str()));
  const llvm::json::Object *Target = Fit.getObject("target");
  ASSERT_NE(Target, nullptr) << Request;
  EXPECT_EQ(Target->getString("base"), "rcx");
  EXPECT_EQ(Target->getInteger("offset"), 2);
  EXPECT_EQ(Target->getInteger("size"), 2);
  EXPECT_EQ(Target->getArray("accesses")->size(), 1u);
  const llvm::json::Array *Candidates = Fit.getArray("candidates");
  ASSERT_TRUE(Candidates && Candidates->size() == 3u);
  const llvm::json::Object &Best = *(*Candidates)[0].getAsObject();
  EXPECT_EQ(Best.getString("name"), "_DEVICE");
  EXPECT_EQ(Best.getInteger("exact"), 1);
  const llvm::json::Object &Size = *(*Best.getArray("fits"))[0].getAsObject();
  EXPECT_EQ(Size.getString("path"), "Size");
  EXPECT_EQ(Size.getString("type"), "uint16_t");
  // A record of the Windows headers the access fits as exactly, such as
  // ACE_HEADER's AceSize, follows the program's own.
  EXPECT_EQ(Best.getString("origin"), "pdb");
  const llvm::json::Object &Next = *(*Candidates)[1].getAsObject();
  EXPECT_EQ(Next.getString("origin"), "header");
  EXPECT_EQ(Next.getInteger("exact"), 1);

  // A pointer to a device's Links, as a list walk holds: the device's type
  // before it and the link where it points.
  llvm::json::Object Walk = parse(neverd_local_types_fit_json(
      Session, R"({"accesses":[{"offset":-8,"size":2},{"offset":0,"size":8}],)"
               R"("text":"device"})"));
  const llvm::json::Object &Links =
      *(*Walk.getArray("candidates"))[0].getAsObject();
  EXPECT_EQ(Links.getString("name"), "_DEVICE");
  EXPECT_EQ(Links.getInteger("shift"), 8);
  EXPECT_EQ(Links.getString("shiftPath"), "Links");
  EXPECT_EQ(Links.getInteger("exact"), 2);
  // Member paths match too.
  llvm::json::Object Member = parse(
      neverd_local_types_fit_json(Session, R"({"text":"dev.links.blink"})"));
  EXPECT_EQ((*Member.getArray("candidates"))[0].getAsObject()->getString(
                "matchedMember"),
            "Links.Blink");

  llvm::json::Object At = parse(
      neverd_local_type_member_json(Session, "_DEVICE", 0x18, 4, nullptr));
  EXPECT_EQ(At.getString("record"), "_DEVICE");
  EXPECT_EQ(At.getString("fit"), "start");
  EXPECT_EQ(At.getString("path"), "MajorFunction[0]");
  EXPECT_EQ(neverd_local_type_member_json(Session, "_NOPE", 0, 1, nullptr),
            nullptr);
  for (const char *Malformed :
       {R"({"limit":0})", R"({"accesses":[{"offset":1}]})",
        R"({"accesses":[{"offset":1,"size":4,"use":"address"}]})",
        R"({"target":{"address":"0x1"}})", "[]"})
    EXPECT_EQ(neverd_local_types_fit_json(Session, Malformed), nullptr)
        << Malformed;

  // T: the displacement shown as the member of _DEVICE it lands on, kept
  // beside the binary; a type the program lacks, or a sign, is refused.
  const neverd_va_t At2 = std::stoull(*Read, nullptr, 16);
  EXPECT_EQ(neverd_operand_format_set(Session, At2, 1,
                                      R"({"base":"struct","type":"_DEVICE"})"),
            0)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(neverd_operand_format_set(Session, At2, 1,
                                      R"({"base":"struct","type":"_NOPE"})"),
            -1);
  EXPECT_EQ(neverd_operand_format_set(
                Session, At2, 1,
                R"({"base":"struct","type":"_DEVICE","negate":true})"),
            -1);
  EXPECT_EQ(neverd_operand_format_set(Session, At2, 1,
                                      R"({"base":"hex","type":"_DEVICE"})"),
            -1);
  const std::string Formats = takeString(neverd_operand_formats_json(Session));
  EXPECT_NE(Formats.find(R"("type":"_DEVICE")"), std::string::npos) << Formats;
  ASSERT_EQ(neverd_operand_formats_save(Session), 0);
  ASSERT_EQ(neverd_operand_formats_load(Session), 0);
  EXPECT_EQ(takeString(neverd_operand_formats_json(Session)), Formats);
}

TEST_F(SessionCAPITest, FunctionDeclarationsBindByAddress) {
  // IDA's Y: the declaration the user gives use() comes before its PDB's,
  // binds each parameter where the convention passes it, and is kept.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "local_types.exe", std::ios::binary);
  const std::string Exe =
      write("local_types.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  neverd_session_set_pdb_path(Session,
                              (Fixtures / "local_types.pdb").string().c_str());
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto parse = [&](const char *Raw) {
    auto Parsed = llvm::json::parse(takeString(Raw));
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << takeString(neverd_last_error(Session));
    return Parsed && Parsed->getAsObject() ? *Parsed->getAsObject()
                                           : llvm::json::Object();
  };
  const int Index = neverd_func_find_by_name(Session, "use");
  ASSERT_GE(Index, 0);
  const neverd_va_t Use = neverd_func_entry(Session, Index);
  const auto decompiled = [&] {
    return takeString(neverd_decompile(Session, Use));
  };
  ASSERT_NE(decompiled().find("Device->Size"), std::string::npos);

  // The declaration the decompiler prints, and where each parameter arrives.
  llvm::json::Object Printed =
      parse(neverd_func_type_json(Session, Use, nullptr));
  EXPECT_EQ(Printed.getBoolean("stated"), false);
  const llvm::json::Array *Params = Printed.getArray("parameters");
  ASSERT_TRUE(Params && Params->size() == 5u)
      << Printed.getString("declaration").value_or("").str();
  EXPECT_EQ((*Params)[0].getAsObject()->getString("name"), "Device");
  EXPECT_EQ((*Params)[0].getAsObject()->getString("location"), "rcx");
  EXPECT_EQ((*Params)[3].getAsObject()->getString("location"), "r9");
  EXPECT_EQ((*Params)[4].getAsObject()->getString("location"), "stack+0x28");

  // What the code does through the first parameter ranks the records.
  const std::string Request =
      llvm::formatv(R"({{"function":"{0:x}","target":{{"parameter":0},)"
                    R"("limit":2})",
                    Use)
          .str();
  llvm::json::Object Fit =
      parse(neverd_local_types_fit_json(Session, Request.c_str()));
  const llvm::json::Object *Target = Fit.getObject("target");
  ASSERT_TRUE(Target) << takeString(neverd_last_error(Session));
  EXPECT_EQ(Target->getString("base"), "rcx");
  EXPECT_EQ(Target->getInteger("parameter"), 0);
  EXPECT_EQ(Target->getArray("accesses")->size(), 1u);
  EXPECT_EQ((*Fit.getArray("candidates"))[0].getAsObject()->getString("name"),
            "_DEVICE");
  // A parameter on the stack has no register to follow.
  const std::string OnStack =
      llvm::formatv(R"({{"function":"{0:x}","target":{{"parameter":4}})", Use)
          .str();
  EXPECT_EQ(neverd_local_types_fit_json(Session, OnStack.c_str()), nullptr);

  // Convert to struct *: the declaration with that parameter's type, and
  // the name the type gives it; nothing changes until it is stated.
  llvm::json::Object Proposed = parse(neverd_func_type_json(
      Session, Use, R"({"parameter":0,"type":"_THREAD_LIKE *Thing"})"));
  const std::string Declaration =
      Proposed.getString("declaration").value_or("").str();
  EXPECT_NE(Declaration.find("_THREAD_LIKE *Thing"), std::string::npos)
      << Declaration;
  EXPECT_NE(Declaration.find("_PACKED *Packed"), std::string::npos)
      << Declaration;
  EXPECT_NE(decompiled().find("Device->Size"), std::string::npos);

  // Stated, it binds ahead of the PDB's: no member of a _THREAD_LIKE is two
  // bytes at +2.
  const std::string Edit =
      llvm::formatv(
          "{0}", llvm::json::Value(llvm::json::Object{{"type", Declaration}}))
          .str();
  ASSERT_EQ(neverd_func_edit(Session, Use, Edit.c_str()), 0)
      << takeString(neverd_last_error(Session));
  std::string Text = decompiled();
  EXPECT_NE(Text.find("_THREAD_LIKE* Thing"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("->Size"), std::string::npos) << Text;
  EXPECT_EQ(
      parse(neverd_func_type_json(Session, Use, nullptr)).getBoolean("stated"),
      true);
  EXPECT_EQ(parse(neverd_func_attributes_json(Session, Use)).getString("type"),
            Declaration);

  // Declarations that do not read, or that NeverD cannot bind, are refused
  // and change nothing.
  for (const char *Bad : {R"j({"type":"int use(NOPE *x)"})j",
                          R"j({"type":"int use(int a, ...)"})j",
                          R"j({"type":"int use(int a, int a)"})j",
                          R"j({"type":"int use(struct _NOPE *x)"})j",
                          R"j({"type":"int use(int a); int other(void)"})j",
                          R"({"type":""})", R"({"type":7})"})
    EXPECT_EQ(neverd_func_edit(Session, Use, Bad), -1) << Bad;
  EXPECT_NE(decompiled().find("_THREAD_LIKE* Thing"), std::string::npos);

  // A check says where a declaration fails before it is stated.
  llvm::json::Object Checked = parse(neverd_func_type_json(
      Session, Use, R"j({"declaration":"int use(_DEVICE *Device, NOPE x)"})j"));
  const llvm::json::Array *Problems = Checked.getArray("problems");
  ASSERT_TRUE(Problems && !Problems->empty());
  EXPECT_EQ((*Problems)[0].getAsObject()->getInteger("column"), 26);
  EXPECT_EQ(
      neverd_func_type_json(Session, Use, R"({"parameter":9,"type":"int"})"),
      nullptr);
  EXPECT_EQ(neverd_func_type_json(Session, Use, R"({"parameter":0})"), nullptr);
  EXPECT_EQ(
      neverd_func_type_json(Session, Use, R"({"parameter":0,"type":"NOPE *"})"),
      nullptr);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("1:1"),
            std::string::npos);
  EXPECT_EQ(neverd_func_type_json(Session, Use,
                                  R"j({"declaration":"int f(void)",)j"
                                  R"("parameter":0,"type":"int"})"),
            nullptr);
  EXPECT_EQ(neverd_func_type_json(Session, Use + 1, nullptr), nullptr);

  // The sidecar keeps it; a load without it hands the PDB's back, and one
  // with it, as an undo's redo writes, states it again.
  ASSERT_EQ(neverd_functions_save(Session), 0);
  std::ifstream Saved(Exe + ".neverd/functions.json");
  const std::string Rows(std::istreambuf_iterator<char>(Saved), {});
  EXPECT_NE(Rows.find("\"type\""), std::string::npos) << Rows;
  write("local_types.exe.neverd/functions.json", "[]");
  ASSERT_EQ(neverd_functions_load(Session), 0);
  EXPECT_NE(decompiled().find("Device->Size"), std::string::npos);
  write("local_types.exe.neverd/functions.json", Rows);
  ASSERT_EQ(neverd_functions_load(Session), 0);
  EXPECT_NE(decompiled().find("_THREAD_LIKE* Thing"), std::string::npos);
  // Null hands the function back to its debug information.
  ASSERT_EQ(neverd_func_edit(Session, Use, R"({"type":null})"), 0);
  EXPECT_NE(decompiled().find("Device->Size"), std::string::npos);
}

TEST_F(SessionCAPITest, FunctionDeclarationsNeedNoDebugInformation) {
  // An image read without its debug information takes the declarations the
  // user gives its functions, of the types the user declares.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "local_types.exe", std::ios::binary);
  const std::string Exe =
      write("local_types.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  neverd_session_set_debug_info_enabled(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_GE(neverd_session_discover_functions(Session), 0)
      << takeString(neverd_last_error(Session));
  const int Index = neverd_func_find_by_name(Session, "use");
  ASSERT_GE(Index, 0);
  const neverd_va_t Use = neverd_func_entry(Session, Index);
  // Another function, which the declaration says nothing of.
  std::optional<neverd_va_t> Other;
  for (int I = 0; I < neverd_func_count(Session) && !Other; ++I)
    if (neverd_func_entry(Session, I) != Use)
      Other = neverd_func_entry(Session, I);
  ASSERT_TRUE(Other);
  const std::string OtherBefore = takeString(neverd_decompile(Session, *Other));
  ASSERT_EQ(takeString(neverd_decompile(Session, Use)).find("->"),
            std::string::npos);

  const std::string Declared = takeString(neverd_local_types_declare(
      Session, "typedef struct DEV { unsigned short Type, Size; } DEV;",
      nullptr));
  ASSERT_NE(Declared.find("\"problems\":[]"), std::string::npos) << Declared;
  ASSERT_EQ(neverd_func_edit(Session, Use,
                             R"({"type":"int use(DEV *Device, void *Thread, )"
                             R"j(void *Packed, void *Forward, int Kind)"})j"),
            0)
      << takeString(neverd_last_error(Session));
  const std::string Text = takeString(neverd_decompile(Session, Use));
  EXPECT_NE(Text.find("Device->Size"), std::string::npos) << Text;
  EXPECT_EQ(takeString(neverd_decompile(Session, *Other)), OtherBefore);
}

TEST_F(SessionCAPITest, KnownRoutinesTakeTheirPrototypesByTheirNames) {
  // A driver without debug information whose exports are named as the
  // Windows kernel's routines, which NeverD's kernel headers declare.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "known_routines.sys", std::ios::binary);
  const std::string Driver =
      write("known_routines.sys",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Driver.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_GE(neverd_session_discover_functions(Session), 0)
      << takeString(neverd_last_error(Session));
  const auto decompile = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? std::string()
                     : takeString(neverd_decompile(
                           Session, neverd_func_entry(Session, Index)));
  };
  // The routine exported twice, as a linker that folds identical functions
  // exports it, is shown under its first name, and takes that prototype.
  const std::string Owner = decompile("IoThreadToProcess");
  EXPECT_NE(Owner.find("/* neverd.prototype: windows-kernel-x64: PEPROCESS "
                       "IoThreadToProcess(PETHREAD Thread) */"),
            std::string::npos)
      << Owner;
  EXPECT_NE(Owner.find(" Thread) {"), std::string::npos) << Owner;
  const std::string Allocate = decompile("ExAllocatePoolWithTag");
  for (const char *Name : {"PoolType", "NumberOfBytes", "Tag"})
    EXPECT_NE(Allocate.find(Name), std::string::npos) << Name << Allocate;
  // One shown under a name the headers do not declare keeps the signature
  // its code gives: the prototype of its other name describes another
  // function.
  EXPECT_EQ(decompile("AnUnknownRoutine").find("neverd.prototype"),
            std::string::npos);
  // KeClearEvent returns nothing and KeResetEvent the event's state: folded,
  // which one a caller follows is unknown, and the code keeps its value.
  const std::string Clear = decompile("KeClearEvent");
  EXPECT_EQ(Clear.find("neverd.prototype"), std::string::npos) << Clear;
  EXPECT_EQ(Clear.find("void KeClearEvent("), std::string::npos) << Clear;
  // The parameters the prototype declares after those the code reads, which
  // its callers pass, follow them.
  const std::string Set = decompile("KeSetEvent");
  EXPECT_NE(Set.find("(PRKEVENT Event, KPRIORITY Increment, BOOLEAN Wait) {"),
            std::string::npos)
      << Set;
  // The whole program's C takes the same prototypes, over the functions the
  // session lets it decompile.
  const std::string All =
      takeString(neverd_decompile_all(Session, Driver.c_str(), 0, 0, 0));
  EXPECT_NE(All.find("/* neverd.prototype: windows-kernel-x64: LONG "
                     "KeSetEvent(PRKEVENT Event, KPRIORITY Increment, "
                     "BOOLEAN Wait) */"),
            std::string::npos)
      << All;
}

TEST_F(SessionCAPITest, KernelImportsPassWhatTheirPrototypesTake) {
  // A driver without debug information that calls routines the kernel
  // exports, which NeverD's kernel headers declare.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "kernel_imports.sys", std::ios::binary);
  const std::string Driver =
      write("kernel_imports.sys",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Driver.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_GE(neverd_session_discover_functions(Session), 0)
      << takeString(neverd_last_error(Session));
  // Owner only jumps to IoThreadToProcess, which takes one parameter, and
  // so passes the one it was given on.
  const std::string Owner = takeString(neverd_decompile(Session, 0x180001000));
  // ntifs.h's official public aliases name _KTHREAD/_KPROCESS; the bundled
  // compatibility headers name _ETHREAD/_EPROCESS. Both are opaque pointers.
  const std::string ThreadType =
      takeString(neverd_local_type_json(Session, "PETHREAD", nullptr));
  const std::string Thread = ThreadType.find("_KTHREAD") != std::string::npos
                                 ? "_KTHREAD"
                                 : "_ETHREAD";
  const std::string Process = Thread == "_KTHREAD" ? "_KPROCESS" : "_EPROCESS";
  EXPECT_NE(Owner.find("Owner(" + Thread + "* arg0) {"), std::string::npos)
      << Owner;
  EXPECT_NE(Owner.find("IoThreadToProcess(arg0)"), std::string::npos) << Owner;
  // The calls take what the prototypes declare and return what they
  // return; the registers the allocation clobbered pass nothing on.
  const int Index = neverd_func_find_by_name(Session, "Probe");
  ASSERT_GE(Index, 0);
  const std::string Probe =
      takeString(neverd_decompile(Session, neverd_func_entry(Session, Index)));
  EXPECT_NE(Probe.find("extern struct " + Process +
                       " *IoThreadToProcess(struct " + Thread + " *Thread);"),
            std::string::npos)
      << Probe;
  EXPECT_NE(Probe.find(std::string("extern void ExFreePoolWithTag(void *P, ") +
                       WindowsUnsignedLongC + " Tag);"),
            std::string::npos)
      << Probe;
  EXPECT_NE(Probe.find("Probe(" + Thread + "* arg0, int64_t arg1) {"),
            std::string::npos)
      << Probe;
  EXPECT_NE(Probe.find(" = IoThreadToProcess(arg0);"), std::string::npos)
      << Probe;
  EXPECT_EQ(Probe.find("unknown"), std::string::npos) << Probe;
}

TEST_F(SessionCAPITest, NewTypesKeepTheImportPrototypesTheyDoNotReach) {
  // The kernel's prototypes the decompiler converted for the driver's calls
  // stay through a type none of them reaches, and a type one reaches takes
  // them again: either way the driver reads as it reads in a session that
  // declared the same types before reading anything.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "kernel_imports.sys", std::ios::binary);
  const std::string Driver =
      write("kernel_imports.sys",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  const auto open = [&](neverd_session_t Each) {
    ASSERT_EQ(neverd_session_load(Each, Driver.c_str()), 1)
        << takeString(neverd_last_error(Each));
    ASSERT_GE(neverd_session_discover_functions(Each), 0)
        << takeString(neverd_last_error(Each));
  };
  const auto read = [](neverd_session_t Each) {
    const int Index = neverd_func_find_by_name(Each, "Probe");
    EXPECT_GE(Index, 0);
    return takeString(neverd_decompile(Each, 0x180001000)) + "\n" +
           takeString(neverd_decompile(Each, neverd_func_entry(Each, Index)));
  };
  const auto declare = [](neverd_session_t Each, const std::string &Source) {
    const std::string Reply =
        takeString(neverd_local_types_declare(Each, Source.c_str(), nullptr));
    auto Parsed = llvm::json::parse(Reply);
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << takeString(neverd_last_error(Each));
    return Parsed && Parsed->getAsObject() ? *Parsed->getAsObject()
                                           : llvm::json::Object();
  };
  const auto fresh = [&](const std::vector<std::string> &Sources) {
    neverd_session_t Plain = neverd_session_create();
    EXPECT_NE(Plain, nullptr);
    open(Plain);
    for (const std::string &Source : Sources)
      (void)declare(Plain, Source);
    const std::string Text = read(Plain);
    neverd_session_destroy(Plain);
    return Text;
  };
  open(Session);
  const std::string Before = read(Session);
  ASSERT_NE(Before.find("IoThreadToProcess"), std::string::npos) << Before;
  // A type nothing names: the converted prototypes stay.
  const std::string Unrelated = "struct ABI_UNRELATED { long long Value; };";
  const auto First = declare(Session, Unrelated);
  EXPECT_EQ(First.getBoolean("unread"), true);
  EXPECT_EQ(First.getBoolean("decompilation"), false);
  EXPECT_EQ(read(Session), fresh({Unrelated}));
  // The process a prototype returns: they take its layout.
  const std::string ThreadType =
      takeString(neverd_local_type_json(Session, "PETHREAD", nullptr));
  const std::string Process = ThreadType.find("_KTHREAD") != std::string::npos
                                  ? "_KPROCESS"
                                  : "_EPROCESS";
  const std::string Reached =
      "struct " + Process + " { long long Header; long long Count; };";
  const auto Second = declare(Session, Reached);
  EXPECT_EQ(Second.getBoolean("unread"), false);
  EXPECT_EQ(read(Session), fresh({Unrelated, Reached}));
}

TEST_F(SessionCAPITest, DriverProviderImportsUseTheirDeclaredSourceABI) {
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  for (const char *File :
       {"driver_provider_imports.sys", "driver_provider_imports_arm64.sys"}) {
    SCOPED_TRACE(File);
    std::ifstream Input(Fixtures / File, std::ios::binary);
    ASSERT_TRUE(Input.good());
    const std::string Driver =
        write(File, std::string(std::istreambuf_iterator<char>(Input), {}));
    ASSERT_EQ(neverd_session_load(Session, Driver.c_str()), 1);
    ASSERT_GE(neverd_session_discover_functions(Session), 0);
    const int Index = neverd_func_find_by_name(Session, "ReadConfiguration");
    ASSERT_GE(Index, 0);
    const auto Entry = neverd_func_entry(Session, Index);
    for (const char *View : {"c", "llvmc"}) {
      SCOPED_TRACE(View);
      const std::string Text =
          takeString(neverd_ir_view_json(Session, Entry, View, 0, 2048));
      auto Parsed = llvm::json::parse(Text);
      ASSERT_TRUE(static_cast<bool>(Parsed)) << Text;
      const auto Source = Parsed->getAsObject()->getString("text");
      ASSERT_TRUE(Source.has_value()) << Text;
      EXPECT_FALSE(Source->contains("unknown value")) << Source->str();
      EXPECT_FALSE(Source->contains("__builtin_trap")) << Source->str();
      EXPECT_TRUE(Source->contains("extern void NdisCloseConfiguration(void *"))
          << Source->str();
      EXPECT_TRUE(Source->contains("extern int32_t NdisOpenConfigurationEx("))
          << Source->str();
      if (std::string_view(View) == "c") {
        EXPECT_TRUE(Source->contains("NdisParameterString")) << Source->str();
      }
    }
  }
}

TEST_F(SessionCAPITest, UserImportsPassWhatTheirPrototypesTake) {
  // A program without debug information that calls routines kernel32,
  // user32 and ntdll export, which NeverD's user mode headers declare, and
  // the kernel's headers the native routines they do not.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "user_imports.exe", std::ios::binary);
  const std::string Program =
      write("user_imports.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_GE(neverd_session_discover_functions(Session), 0)
      << takeString(neverd_last_error(Session));
  // A program of the console subsystem joins the user mode headers, then
  // the kernel's for the native API.
  auto Parsed =
      llvm::json::parse(takeString(neverd_local_types_json(Session, nullptr)));
  ASSERT_TRUE(static_cast<bool>(Parsed));
  const llvm::json::Array *Headers = Parsed->getAsObject()->getArray("headers");
  ASSERT_NE(Headers, nullptr);
  ASSERT_EQ(Headers->size(), 2u);
  EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"), "windows-user-x64");
  EXPECT_EQ((*Headers)[1].getAsObject()->getString("name"),
            "windows-kernel-x64");
  const auto decompile = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? std::string()
                     : takeString(neverd_decompile(
                           Session, neverd_func_entry(Session, Index)));
  };
  // Open passes the name it was given on as the first of CreateFileW's
  // seven parameters.
  const std::string Open = decompile("Open");
  EXPECT_NE(Open.find("Open(uint16_t* arg0) {"), std::string::npos) << Open;
  EXPECT_NE(Open.find("CreateFileW(arg0, 0x80000000, 1, 0, 3, 0, 0)"),
            std::string::npos)
      << Open;
  // GetLastError takes nothing; CloseHandle and ZwClose, which phnt's
  // native API declares, take the handle.
  const std::string Probe = decompile("Probe");
  EXPECT_NE(Probe.find("GetLastError()"), std::string::npos) << Probe;
  EXPECT_NE(Probe.find(std::string("extern ") + WindowsLongC +
                       " ZwClose(void *Handle);"),
            std::string::npos)
      << Probe;
  EXPECT_NE(Probe.find("Probe(void* arg0) {"), std::string::npos) << Probe;
  EXPECT_NE(Probe.find("ZwClose(arg0)"), std::string::npos) << Probe;
  // LLVM-C declares the imports it calls that no header it includes
  // declares, and passes them what their prototypes take.
  const std::string Lowered = takeString(neverd_decompile_llvm_ex(
      Session,
      neverd_func_entry(Session, neverd_func_find_by_name(Session, "Probe")),
      0));
  EXPECT_NE(Lowered.find(std::string("extern ") + WindowsUnsignedLongC +
                         " GetLastError(void);"),
            std::string::npos)
      << Lowered;
  EXPECT_NE(Lowered.find(std::string("extern ") + WindowsLongC +
                         " ZwClose(void *Handle);"),
            std::string::npos)
      << Lowered;
  EXPECT_NE(Lowered.find("(GetLastError())"), std::string::npos) << Lowered;
  // A definition named as a routine the headers declare that reads none of
  // its parameters shows those the prototype declares.
  const std::string Atoms = decompile("InitAtomTable");
  // Microsoft spells the Win32 boolean BOOL, mingw-w64 spells it WINBOOL.
  EXPECT_TRUE(std::regex_search(
      Atoms, std::regex(R"(\b(BOOL|WINBOOL) InitAtomTable\(DWORD nSize\) \{)")))
      << Atoms;
  // ExitProcess returns to no caller: Finish ends at its call, where it
  // would run on into the trap after it and the function after that.
  const std::string Finish = decompile("Finish");
  EXPECT_NE(Finish.find("extern _Noreturn void ExitProcess(uint32_t uExitCode) "
                        "__attribute__((noreturn));"),
            std::string::npos)
      << Finish;
  EXPECT_EQ(Finish.find("__debugbreak"), std::string::npos) << Finish;
  EXPECT_EQ(Finish.find("sub_14000108E"), std::string::npos) << Finish;
}

TEST_F(SessionCAPITest, X86ImportsTakeTheirStdcallPrototypes) {
  // A 32-bit program calling routines kernel32, user32 and ntdll export,
  // __stdcall as WINAPI declares them.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "user_imports_x86.exe", std::ios::binary);
  const std::string Program =
      write("user_imports_x86.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_GE(neverd_session_discover_functions(Session), 0)
      << takeString(neverd_last_error(Session));
  // It joins the x86 user mode headers, then the x86 kernel's.
  auto Parsed =
      llvm::json::parse(takeString(neverd_local_types_json(Session, nullptr)));
  ASSERT_TRUE(static_cast<bool>(Parsed));
  const llvm::json::Array *Headers = Parsed->getAsObject()->getArray("headers");
  ASSERT_TRUE(Headers && Headers->size() == 2u);
  EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"), "windows-user-x86");
  EXPECT_EQ((*Headers)[1].getAsObject()->getString("name"),
            "windows-kernel-x86");
  EXPECT_EQ(Parsed->getAsObject()->getString("dataModel"), "ILP32");
  const auto decompile = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? std::string()
                     : takeString(neverd_decompile(
                           Session, neverd_func_entry(Session, Index)));
  };
  // The declarations say the callee pops its arguments, as it does.
  const std::string Open = decompile("Open");
  EXPECT_NE(Open.find("extern __attribute__((stdcall)) void *CreateFileW("
                      "const uint16_t *lpFileName,"),
            std::string::npos)
      << Open;
  EXPECT_NE(
      Open.find("CreateFileW((const uint16_t *)(uintptr_t)arg0, 0x80000000, "
                "1, 0, 3, 0, 0)"),
      std::string::npos)
      << Open;
  const std::string Probe = decompile("Probe");
  EXPECT_NE(Probe.find(std::string("extern __attribute__((stdcall)) ") +
                       WindowsLongC + " ZwClose(void *Handle);"),
            std::string::npos)
      << Probe;
  // ExitProcess returns to no caller.  Finish is found though only its
  // export names it: Start inlines it and ends the code at ExitProcess.
  const std::string Finish = decompile("Finish");
  EXPECT_NE(Finish.find("ExitProcess(uint32_t uExitCode) "
                        "__attribute__((noreturn));"),
            std::string::npos)
      << Finish;
  EXPECT_EQ(Finish.find("return (int32_t)sub_"), std::string::npos) << Finish;
  // The two distance words form one LARGE_INTEGER. The remaining arguments
  // are the address of Position and the zero move method.
  const std::string Seek = decompile("Seek");
  const auto Call = llvm::StringRef(Seek)
                        .rsplit("= SetFilePointerEx(")
                        .second.split('\n')
                        .first;
  const auto [File, Tail] = Call.split(", ");
  const auto [Inputs, Method] = Tail.rsplit(", ");
  const auto [Distance, Position] = Inputs.rsplit(", ");
  EXPECT_TRUE(File.contains("arg0")) << Seek;
  EXPECT_TRUE(Distance.contains("_LARGE_INTEGER")) << Seek;
  EXPECT_TRUE(Distance.ends_with("})")) << Seek;
  ASSERT_NE(Distance.find("arg2"), llvm::StringRef::npos) << Seek;
  EXPECT_LT(Distance.find("arg1"), Distance.find("arg2")) << Seek;
  EXPECT_TRUE(Position.contains("&stack_storage.")) << Seek;
  EXPECT_EQ(Method, "0);") << Seek;
}

TEST_F(SessionCAPITest, ARM64ImportsPassWhatTheirPrototypesCount) {
  // An ARM64 program calling routines kernel32, user32 and ntdll export.  The
  // setup of each call gives it its arguments, and an import's prototype
  // counts them.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "user_imports_arm64.exe", std::ios::binary);
  const std::string Program =
      write("user_imports_arm64.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Program.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_GE(neverd_session_discover_functions(Session), 0)
      << takeString(neverd_last_error(Session));
  // Native calls use the ARM64 kernel declarations after the user library.
  auto Parsed =
      llvm::json::parse(takeString(neverd_local_types_json(Session, nullptr)));
  ASSERT_TRUE(static_cast<bool>(Parsed));
  const llvm::json::Array *Headers = Parsed->getAsObject()->getArray("headers");
  ASSERT_TRUE(Headers && Headers->size() == 2u);
  EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"),
            "windows-user-arm64");
  EXPECT_EQ((*Headers)[1].getAsObject()->getString("name"),
            "windows-kernel-arm64");
  EXPECT_EQ(Parsed->getAsObject()->getString("dataModel"), "LLP64");
  const auto decompile = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? std::string()
                     : takeString(neverd_decompile(
                           Session, neverd_func_entry(Session, Index)));
  };
  // Open jumps to CreateFileW through its slot and passes its own argument
  // on in x0, which it never writes.
  const std::string Open = decompile("Open");
  EXPECT_NE(Open.find("Open(uint16_t* arg0)"), std::string::npos) << Open;
  EXPECT_NE(Open.find("CreateFileW(arg0, 0x80000000, 1, 0, 3, 0, 0)"),
            std::string::npos)
      << Open;
  // GetLastError takes nothing: the x0 Probe was called with is none.
  // ZwClose takes the handle, as phnt's native API declares it.
  const std::string Probe = decompile("Probe");
  EXPECT_NE(Probe.find("GetLastError()"), std::string::npos) << Probe;
  EXPECT_EQ(Probe.find("GetLastError(arg0"), std::string::npos) << Probe;
  EXPECT_NE(Probe.find(std::string("extern ") + WindowsLongC +
                       " ZwClose(void *Handle);"),
            std::string::npos)
      << Probe;
  // ExitProcess takes the code. A captured import keeps its pointer type and
  // BRK; a proven unchanged observation may name the no-return import.
  const std::string Finish = decompile("Finish");
  if (Finish.find("__imp_ExitProcess") != std::string::npos) {
    EXPECT_NE(Finish.find("extern void (*__imp_ExitProcess)(uint32_t);"),
              std::string::npos)
        << Finish;
    EXPECT_NE(Finish.find("__imp_ExitProcess(arg0);"), std::string::npos)
        << Finish;
    EXPECT_NE(Finish.find("brk #0x1"), std::string::npos) << Finish;
  } else {
    EXPECT_NE(Finish.find("ExitProcess(uint32_t uExitCode) "
                          "__attribute__((noreturn));"),
              std::string::npos)
        << Finish;
    EXPECT_NE(Finish.find("ExitProcess(arg0);"), std::string::npos) << Finish;
  }
  EXPECT_EQ(Finish.find("unknown value"), std::string::npos) << Finish;
  // LLVM C uses the same import contracts, including the zero-argument call.
  for (const char *Name : {"Open", "Probe", "Window", "Finish"}) {
    SCOPED_TRACE(Name);
    const int Index = neverd_func_find_by_name(Session, Name);
    ASSERT_GE(Index, 0);
    const auto Entry = neverd_func_entry(Session, Index);
    const std::string JSON =
        takeString(neverd_ir_view_json(Session, Entry, "llvmc", 0, 2048));
    auto View = llvm::json::parse(JSON);
    ASSERT_TRUE(static_cast<bool>(View)) << JSON;
    const auto Source = View->getAsObject()->getString("text");
    ASSERT_TRUE(Source.has_value()) << JSON;
    EXPECT_FALSE(Source->contains("unknown value")) << Source->str();
    if (std::string_view(Name) == "Finish") {
      EXPECT_TRUE(Source->contains("void ExitProcess(uint32_t uExitCode)"))
          << Source->str();
    } else
      EXPECT_FALSE(Source->contains("__builtin_trap")) << Source->str();
    if (std::string_view(Name) == "Probe")
      EXPECT_TRUE(Source->contains("GetLastError()")) << Source->str();
  }
  // CreateWindowExW takes twelve: the last four are on the stack.
  const std::string Window = decompile("Window");
  EXPECT_NE(Window.find(
                "0x10000000, 1, 2, 3, 4, (struct HWND__ *)(uintptr_t)arg0, 0, "
                "(struct HINSTANCE__ *)(uintptr_t)arg1, 0);"),
            std::string::npos)
      << Window;
}

TEST_F(SessionCAPITest, LinuxProgramsJoinTheirGlibcLibrary) {
  // A Linux program on glibc joins its architecture's library, laid out as
  // its compilers lay records out: stat takes glibc's prototype, and the
  // local whose address it takes is glibc's struct stat, spelled by its tag
  // beside the function of its name.
  struct Program {
    const char *File, *Library, *Model, *ABI;
    int64_t Stat;
    // Whether LLVM-C declares the frame slot stat fills as the record (an
    // i386 call's stack slots stay bytes).
    bool StatLocal;
    // The size of its long double, which glibc's long_double_t names: the
    // x87's, a quad, or on 32-bit ARM a double.
    int64_t LongDouble;
  };
  const Program Programs[] = {
      {"linux_libc_calls_x64", "linux-x64", "LP64", "itanium", 144, true, 16},
      {"linux_libc_calls_x86", "linux-x86", "ILP32", "i386-sysv", 88, false,
       12},
      {"linux_libc_calls_arm64", "linux-arm64", "LP64", "itanium", 128, true,
       16},
      {"linux_libc_calls_arm", "linux-arm", "ILP32", "aapcs32", 88, true, 8},
  };
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  for (const Program &P : Programs) {
    SCOPED_TRACE(P.File);
    std::ifstream Input(Fixtures / P.File, std::ios::binary);
    const std::string Path =
        write(P.File, std::string(std::istreambuf_iterator<char>(Input), {}));
    neverd_session_t Linux = neverd_session_create();
    ASSERT_NE(Linux, nullptr);
    const auto Destroy =
        llvm::make_scope_exit([&] { neverd_session_destroy(Linux); });
    ASSERT_EQ(neverd_session_load(Linux, Path.c_str()), 1)
        << takeString(neverd_last_error(Linux));
    ASSERT_GE(neverd_session_discover_functions(Linux), 0)
        << takeString(neverd_last_error(Linux));
    auto Parsed =
        llvm::json::parse(takeString(neverd_local_types_json(Linux, nullptr)));
    ASSERT_TRUE(static_cast<bool>(Parsed));
    const llvm::json::Object &Types = *Parsed->getAsObject();
    EXPECT_EQ(Types.getString("dataModel"), P.Model);
    EXPECT_EQ(Types.getString("recordABI"), P.ABI);
    const llvm::json::Array *Headers = Types.getArray("headers");
    ASSERT_TRUE(Headers && Headers->size() == 1u);
    EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"), P.Library);
    auto Stat = llvm::json::parse(
        takeString(neverd_local_type_json(Linux, "stat", nullptr)));
    ASSERT_TRUE(static_cast<bool>(Stat));
    EXPECT_EQ(Stat->getAsObject()->getInteger("size"), P.Stat);
    auto LongDouble = llvm::json::parse(
        takeString(neverd_local_type_json(Linux, "long_double_t", nullptr)));
    ASSERT_TRUE(static_cast<bool>(LongDouble));
    EXPECT_EQ(LongDouble->getAsObject()->getInteger("size"), P.LongDouble);

    const int Index = neverd_func_find_by_name(Linux, "Size");
    ASSERT_GE(Index, 0);
    const neverd_va_t Entry = neverd_func_entry(Linux, Index);
    // stat's path is glibc's const char *; the record it fills is reached
    // through the same struct stat * as <sys/stat.h>'s declaration. No
    // typedef names the record stat, the function's name.
    const std::string HighC = takeString(neverd_decompile(Linux, Entry));
    const bool TypedPath = std::string_view(P.Model) == "LP64";
    if (TypedPath)
      EXPECT_NE(HighC.find("Size(char* arg0) {"), std::string::npos) << HighC;
    EXPECT_NE(HighC.find(
                  TypedPath
                      ? "stat(arg0, (struct stat *)&"
                      : "stat((const char *)(uintptr_t)arg0, (struct stat *)&"),
              std::string::npos)
        << HighC;
    EXPECT_EQ(HighC.find("typedef struct stat stat;"), std::string::npos)
        << HighC;
    const std::string LLVMC = takeString(neverd_decompile_llvm(Linux, Entry));
    EXPECT_EQ(LLVMC.find("    stat var_"), std::string::npos) << LLVMC;
    if (P.StatLocal) {
      EXPECT_NE(LLVMC.find("struct stat var_"), std::string::npos) << LLVMC;
      EXPECT_NE(LLVMC.find(".st_size"), std::string::npos) << LLVMC;
    }
  }
}

TEST_F(SessionCAPITest, AndroidProgramsJoinTheirBionicLibrary) {
  // An Android program, which asks for Android's dynamic linker, and a
  // native library an APK holds, which only the NDK's identification note
  // marks, join bionic's library of their architecture, not glibc's: a
  // 32-bit pthread_mutex_t is one word, and bionic's struct stat is not
  // glibc's.
  struct Program {
    const char *File, *Library, *Model, *ABI;
    int64_t Stat, Mutex;
  };
  const Program Programs[] = {
      {"android_libc_calls_arm64", "android-arm64", "LP64", "itanium", 128, 40},
      {"android_libc_calls_arm", "android-arm", "ILP32", "aapcs32", 104, 4},
  };
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  for (const Program &P : Programs) {
    SCOPED_TRACE(P.File);
    std::ifstream Input(Fixtures / P.File, std::ios::binary);
    const std::string Path =
        write(P.File, std::string(std::istreambuf_iterator<char>(Input), {}));
    neverd_session_t Android = neverd_session_create();
    ASSERT_NE(Android, nullptr);
    const auto Destroy =
        llvm::make_scope_exit([&] { neverd_session_destroy(Android); });
    ASSERT_EQ(neverd_session_load(Android, Path.c_str()), 1)
        << takeString(neverd_last_error(Android));
    ASSERT_GE(neverd_session_discover_functions(Android), 0)
        << takeString(neverd_last_error(Android));
    auto Parsed = llvm::json::parse(
        takeString(neverd_local_types_json(Android, nullptr)));
    ASSERT_TRUE(static_cast<bool>(Parsed));
    const llvm::json::Object &Types = *Parsed->getAsObject();
    EXPECT_EQ(Types.getString("dataModel"), P.Model);
    EXPECT_EQ(Types.getString("recordABI"), P.ABI);
    const llvm::json::Array *Headers = Types.getArray("headers");
    ASSERT_TRUE(Headers && Headers->size() == 1u);
    EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"), P.Library);
    for (const auto &[Name, Size] :
         {std::pair<const char *, int64_t>{"stat", P.Stat},
          {"pthread_mutex_t", P.Mutex}}) {
      auto Type = llvm::json::parse(
          takeString(neverd_local_type_json(Android, Name, nullptr)));
      ASSERT_TRUE(static_cast<bool>(Type)) << Name;
      EXPECT_EQ(Type->getAsObject()->getInteger("size"), Size) << Name;
    }
    // read takes bionic's prototype: the descriptor, the buffer, the count.
    const int Index = neverd_func_find_by_name(Android, "Read");
    ASSERT_GE(Index, 0);
    const std::string Read = takeString(
        neverd_decompile(Android, neverd_func_entry(Android, Index)));
    EXPECT_NE(Read.find("read("), std::string::npos) << Read;
    EXPECT_NE(Read.find(", 0x40)"), std::string::npos) << Read;
    // <pthread.h> declares pthread_mutex_init and its pthread_mutex_t, a
    // typedef of an unnamed record, which no typedef of the output's names
    // again.
    const int LockIndex = neverd_func_find_by_name(Android, "Lock");
    ASSERT_GE(LockIndex, 0);
    for (bool Lowered : {false, true}) {
      SCOPED_TRACE(Lowered ? "LLVM C" : "High C");
      const auto Entry = neverd_func_entry(Android, LockIndex);
      const std::string Lock =
          takeString(Lowered ? neverd_decompile_llvm_ex(Android, Entry, 0)
                             : neverd_decompile(Android, Entry));
      EXPECT_NE(Lock.find("#include <pthread.h>"), std::string::npos) << Lock;
      EXPECT_NE(Lock.find("pthread_mutex_init("), std::string::npos) << Lock;
      EXPECT_EQ(Lock.find("typedef struct pthread_mutex_t"), std::string::npos)
          << Lock;
    }
  }
}

TEST_F(SessionCAPITest, MuslProgramsJoinTheirMuslLibrary) {
  // A program that asks for musl's dynamic linker joins musl's library of
  // its architecture, not glibc's: a 32-bit program's time_t is 64 bits, so
  // its struct stat is musl's, and the stat it imports is __stat_time64,
  // which takes stat's prototype.  <sys/stat.h> declares stat, whose record
  // the call reaches through its pointer type, and no typedef names it as the
  // function; the output declares __stat_time64 itself, with the record's
  // type.  No typedef names the record there either, which is spelled by
  // its tag: the C library has a function of its name, which a header the
  // unit includes may declare.
  struct Program {
    const char *File, *Library, *Model, *ABI;
    int64_t StatSize;
    const char *Call;
    bool StatTypedef;
  };
  const Program Programs[] = {
      {"musl_libc_calls_x64", "musl-x64", "LP64", "itanium", 144,
       "stat(arg0, (struct stat *)&", false},
      {"musl_libc_calls_x86", "musl-x86", "ILP32", "i386-sysv", 144,
       "__stat_time64((const char *)(uintptr_t)arg0, (struct stat *)&", false},
  };
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  for (const Program &P : Programs) {
    SCOPED_TRACE(P.File);
    std::ifstream Input(Fixtures / P.File, std::ios::binary);
    const std::string Path =
        write(P.File, std::string(std::istreambuf_iterator<char>(Input), {}));
    neverd_session_t Musl = neverd_session_create();
    ASSERT_NE(Musl, nullptr);
    const auto Destroy =
        llvm::make_scope_exit([&] { neverd_session_destroy(Musl); });
    ASSERT_EQ(neverd_session_load(Musl, Path.c_str()), 1)
        << takeString(neverd_last_error(Musl));
    ASSERT_GE(neverd_session_discover_functions(Musl), 0)
        << takeString(neverd_last_error(Musl));
    auto Parsed =
        llvm::json::parse(takeString(neverd_local_types_json(Musl, nullptr)));
    ASSERT_TRUE(static_cast<bool>(Parsed));
    const llvm::json::Object &Types = *Parsed->getAsObject();
    EXPECT_EQ(Types.getString("dataModel"), P.Model);
    EXPECT_EQ(Types.getString("recordABI"), P.ABI);
    const llvm::json::Array *Headers = Types.getArray("headers");
    ASSERT_TRUE(Headers && Headers->size() == 1u);
    EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"), P.Library);
    auto Stat = llvm::json::parse(
        takeString(neverd_local_type_json(Musl, "stat", nullptr)));
    ASSERT_TRUE(static_cast<bool>(Stat));
    EXPECT_EQ(Stat->getAsObject()->getInteger("size"), P.StatSize);

    const int Index = neverd_func_find_by_name(Musl, "Size");
    ASSERT_GE(Index, 0);
    const std::string HighC =
        takeString(neverd_decompile(Musl, neverd_func_entry(Musl, Index)));
    if (std::string_view(P.Model) == "LP64")
      EXPECT_NE(HighC.find("Size(char* arg0) {"), std::string::npos) << HighC;
    EXPECT_NE(HighC.find(P.Call), std::string::npos) << HighC;
    EXPECT_EQ(HighC.find("typedef struct stat stat;") != std::string::npos,
              P.StatTypedef)
        << HighC;
  }
}

TEST_F(SessionCAPITest, DarwinProgramsJoinTheirPlatformsLibrary) {
  // A Mach-O program joins the library of the platform its build version
  // names, for its architecture: macOS's on x64 and ARM64, iOS's on ARM64.
  // An x64 program imports stat as stat$INODE64, which takes stat's
  // prototype under that name: the output declares it with its assembler
  // name, a char * path and the struct stat it fills.  ARM64's stat is
  // <sys/stat.h>'s, whose record the call reaches through void *.
  struct Program {
    const char *File, *Library, *ABI, *Call, *Declaration;
  };
  const Program Programs[] = {
      {"darwin_libc_calls_x64", "macos-x64", "itanium",
       "stat_INODE64(arg0, (struct stat*)&",
       "extern int32_t stat_INODE64(char* arg0, struct stat* arg1) "
       "__asm__(\"_stat$INODE64\");"},
      {"darwin_libc_calls_arm64", "macos-arm64", "apple-arm64",
       "stat(arg0, (void*)&", "#include <sys/stat.h>"},
      {"darwin_libc_calls_ios_arm64", "ios-arm64", "apple-arm64",
       "stat(arg0, (void*)&", "#include <sys/stat.h>"},
  };
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  for (const Program &P : Programs) {
    SCOPED_TRACE(P.File);
    std::ifstream Input(Fixtures / P.File, std::ios::binary);
    const std::string Path =
        write(P.File, std::string(std::istreambuf_iterator<char>(Input), {}));
    neverd_session_t Darwin = neverd_session_create();
    ASSERT_NE(Darwin, nullptr);
    const auto Destroy =
        llvm::make_scope_exit([&] { neverd_session_destroy(Darwin); });
    ASSERT_EQ(neverd_session_load(Darwin, Path.c_str()), 1)
        << takeString(neverd_last_error(Darwin));
    ASSERT_GE(neverd_session_discover_functions(Darwin), 0)
        << takeString(neverd_last_error(Darwin));
    auto Parsed =
        llvm::json::parse(takeString(neverd_local_types_json(Darwin, nullptr)));
    ASSERT_TRUE(static_cast<bool>(Parsed));
    const llvm::json::Object &Types = *Parsed->getAsObject();
    EXPECT_EQ(Types.getString("dataModel"), "LP64");
    EXPECT_EQ(Types.getString("recordABI"), P.ABI);
    const llvm::json::Array *Headers = Types.getArray("headers");
    ASSERT_TRUE(Headers && Headers->size() == 1u);
    EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"), P.Library);
    auto Stat = llvm::json::parse(
        takeString(neverd_local_type_json(Darwin, "stat", nullptr)));
    ASSERT_TRUE(static_cast<bool>(Stat));
    EXPECT_EQ(Stat->getAsObject()->getInteger("size"), 144);

    const int Index = neverd_func_find_by_name(Darwin, "_Size");
    ASSERT_GE(Index, 0);
    const std::string HighC =
        takeString(neverd_decompile(Darwin, neverd_func_entry(Darwin, Index)));
    EXPECT_NE(HighC.find("Size(char* arg0) {"), std::string::npos) << HighC;
    EXPECT_NE(HighC.find(P.Call), std::string::npos) << HighC;
    EXPECT_NE(HighC.find(P.Declaration), std::string::npos) << HighC;
  }
}

TEST_F(SessionCAPITest, CalleeSignaturesReadOnceServeLaterSelections) {
  // Where a call takes its arguments from its caller's setup, a selection
  // reads its callees' bodies for their signatures.  Later selections of the
  // image take the callees they share as read, and every function decompiles,
  // directly and through LLVM, as in a session that reads them afresh.
  for (const char *Fixture : {"linux_libc_calls_arm64", "linux_libc_calls_arm",
                              "linux_libc_calls_x86"}) {
    SCOPED_TRACE(Fixture);
    std::ifstream Input(std::filesystem::path(__FILE__).parent_path() /
                            "types" / "fixtures" / Fixture,
                        std::ios::binary);
    const std::string Path =
        write(Fixture, std::string(std::istreambuf_iterator<char>(Input), {}));
    neverd_session_t Kept = neverd_session_create();
    ASSERT_NE(Kept, nullptr);
    auto CloseKept =
        llvm::make_scope_exit([&] { neverd_session_destroy(Kept); });
    ASSERT_EQ(neverd_session_load(Kept, Path.c_str()), 1)
        << takeString(neverd_last_error(Kept));
    ASSERT_GE(neverd_session_discover_functions(Kept), 0);
    std::vector<neverd_va_t> Entries;
    for (int I = 0; I < neverd_func_count(Kept); ++I)
      Entries.push_back(neverd_func_entry(Kept, I));
    ASSERT_FALSE(Entries.empty());
    for (const neverd_va_t Entry : Entries) {
      SCOPED_TRACE(Entry);
      const std::string Source = takeString(neverd_decompile(Kept, Entry));
      // The LLVM route recovers the calls again, with the same memo.
      const std::string Llvm = takeString(neverd_decompile_llvm(Kept, Entry));
      neverd_session_t Fresh = neverd_session_create();
      ASSERT_NE(Fresh, nullptr);
      auto CloseFresh =
          llvm::make_scope_exit([&] { neverd_session_destroy(Fresh); });
      ASSERT_EQ(neverd_session_load(Fresh, Path.c_str()), 1);
      ASSERT_GE(neverd_session_discover_functions(Fresh), 0);
      EXPECT_EQ(takeString(neverd_decompile(Fresh, Entry)), Source);
      EXPECT_EQ(takeString(neverd_decompile_llvm(Fresh, Entry)), Llvm);
    }
    const neverd::OmittedCalleeMemo *Memo =
        neverd::PipelineTestPeer::calleeSignatures(
            neverd::sdk::toSession(Kept)->AnalysisCache);
    ASSERT_NE(Memo, nullptr);
    EXPECT_FALSE(Memo->Callees.empty());
    // Where only the counts of prototyped imports vary between selections
    // (AArch64 and ARM), a callee reads those of every import, so one
    // conversion serves every selection.
    if (llvm::StringRef(Fixture) != "linux_libc_calls_x86")
      for (const auto &[Entry, Callee] : Memo->Callees) {
        SCOPED_TRACE(Entry);
        EXPECT_LE(Callee.Conversions.size(), 1u);
      }
    // The bodies a selection read keep the probes that found the parameters
    // they forward, which the later selections took where they read the same.
    size_t Probed = 0;
    for (const auto &[Entry, Callee] : Memo->Callees)
      for (const auto &Conversion : Callee.Conversions) {
        EXPECT_LE(Conversion.Probes.size(),
                  neverd::OmittedCalleeMemo::MaxProbes);
        Probed += !Conversion.Probes.empty();
      }
    EXPECT_GT(Probed, 0u);
  }
}

TEST_F(SessionCAPITest, AProgramsOwnDeclarationOfAnImportDecides) {
  // The user declares the routine a program imports as read, as a library of
  // its own may export it: every call passes the parameters it declares, in
  // both C backends, whatever the C library's read takes. With none, the
  // call passes none; with four, the fourth too, from the register or
  // the stack slot the convention gives it: on x64, i386, AArch64 and ARM,
  // including Mach-O's automatic Darwin SDK source-call bindings.
  for (const char *Fixture :
       {"linux_libc_calls_x64", "linux_libc_calls_x86",
        "linux_libc_calls_arm64", "linux_libc_calls_arm",
        "darwin_libc_calls_x64", "darwin_libc_calls_arm64",
        "darwin_libc_calls_ios_arm64"})
    for (const auto &[Declaration, Count] :
         {std::pair<const char *, size_t>{"long read(void);", 0},
          {"long read(int File);", 1},
          {"long read(int File, void *Buffer, unsigned long Count, int "
           "Extra);",
           4}}) {
      SCOPED_TRACE(std::string(Fixture) + ": " + Declaration);
      std::ifstream Input(std::filesystem::path(__FILE__).parent_path() /
                              "types" / "fixtures" / Fixture,
                          std::ios::binary);
      const std::string Path = write(
          Fixture, std::string(std::istreambuf_iterator<char>(Input), {}));
      neverd_session_t Own = neverd_session_create();
      ASSERT_NE(Own, nullptr);
      auto Close = llvm::make_scope_exit([&] { neverd_session_destroy(Own); });
      ASSERT_EQ(neverd_session_load(Own, Path.c_str()), 1)
          << takeString(neverd_last_error(Own));
      ASSERT_GE(neverd_session_discover_functions(Own), 0);
      const bool Darwin = llvm::StringRef(Fixture).starts_with("darwin_");
      const int Index =
          neverd_func_find_by_name(Own, Darwin ? "_Read" : "Read");
      ASSERT_GE(Index, 0);
      const neverd_va_t Entry = neverd_func_entry(Own, Index);
      const std::string Before = takeString(neverd_decompile(Own, Entry));
      EXPECT_EQ(
          callArguments(Before, "Read", Darwin ? "neverd_darwin_read" : "read")
              .size(),
          3u)
          << Before;
      const std::string Declared =
          takeString(neverd_local_types_declare(Own, Declaration, nullptr));
      ASSERT_NE(Declared.find("\"read\""), std::string::npos) << Declared;
      for (const std::string &Text :
           {takeString(neverd_decompile(Own, Entry)),
            takeString(neverd_decompile_llvm(Own, Entry))}) {
        const std::vector<std::string> Arguments =
            callArguments(Text, "Read", "read");
        ASSERT_EQ(Arguments.size(), Count) << Text;
        if (Count)
          EXPECT_NE(Arguments[0].find("arg0"), std::string::npos) << Text;
        if (Count == 4 && Darwin)
          EXPECT_NE(Arguments[3].find("arg3"), std::string::npos) << Text;
        EXPECT_EQ(Text.find("neverd_darwin_read"), std::string::npos) << Text;
      }
    }
}

TEST_F(SessionCAPITest, AUserDeclarationOfAHeadersRoutineDeclaresItself) {
  // The user declares read with one parameter.  A function that calls read
  // alone declares it as the user does, without <unistd.h>, which declares
  // the C library's read.  One that calls write too keeps the header for
  // write, so read takes another identifier, which links by read's name.
  // Either is C a compiler takes, in both C backends.
  struct Case {
    const char *Fixture;
    const char *Function;
    bool Header;
  };
  for (const Case &C : {Case{"linux_libc_calls_x64", "Read", false},
                        Case{"user_declared_calls_x64", "Copy", true}}) {
    SCOPED_TRACE(C.Fixture);
    for (bool Opaque : {false, true}) {
      SCOPED_TRACE(Opaque);
      std::ifstream Input(std::filesystem::path(__FILE__).parent_path() /
                              "types" / "fixtures" / C.Fixture,
                          std::ios::binary);
      const std::string Path =
          write(std::string(C.Fixture) + (Opaque ? "-opaque" : ""),
                std::string(std::istreambuf_iterator<char>(Input), {}));
      neverd_session_t Own = neverd_session_create();
      ASSERT_NE(Own, nullptr);
      auto Close = llvm::make_scope_exit([&] { neverd_session_destroy(Own); });
      ASSERT_EQ(neverd_session_load(Own, Path.c_str()), 1)
          << takeString(neverd_last_error(Own));
      ASSERT_GE(neverd_session_discover_functions(Own), 0);
      const int Index = neverd_func_find_by_name(Own, C.Function);
      ASSERT_GE(Index, 0);
      const neverd_va_t Entry = neverd_func_entry(Own, Index);
      const char *Declaration =
          Opaque ? "union Token; long read(union Token *Value);"
                 : "long read(int File);";
      const std::string Declared =
          takeString(neverd_local_types_declare(Own, Declaration, nullptr));
      ASSERT_NE(Declared.find("\"read\""), std::string::npos) << Declared;
      const std::string Callee = C.Header ? "read_2" : "read";
      for (bool Reopen : {false, true}) {
        SCOPED_TRACE(Reopen);
        if (Reopen) {
          ASSERT_EQ(neverd_type_declarations_save(Own), 0)
              << takeString(neverd_last_error(Own));
          neverd_session_destroy(Own);
          Own = neverd_session_create();
          ASSERT_NE(Own, nullptr);
          ASSERT_EQ(neverd_session_load(Own, Path.c_str()), 1)
              << takeString(neverd_last_error(Own));
          ASSERT_GE(neverd_session_discover_functions(Own), 0);
        }
        for (bool Lowered : {false, true}) {
          SCOPED_TRACE(Lowered);
          const std::string Text =
              takeString(Lowered ? neverd_decompile_llvm(Own, Entry)
                                 : neverd_decompile(Own, Entry));
          EXPECT_EQ(Text.find("#include <unistd.h>") != std::string::npos,
                    C.Header)
              << Text;
          // The routine is declared before the function that calls it.
          const size_t Definition = Text.find(std::string(C.Function) + "(");
          ASSERT_NE(Definition, std::string::npos) << Text;
          const llvm::StringRef Declarations =
              llvm::StringRef(Text).take_front(Definition);
          EXPECT_TRUE(Declarations.contains(" " + Callee + "(")) << Text;
          EXPECT_EQ(Declarations.contains("__asm__(\"read\")"), C.Header)
              << Text;
          if (Opaque) {
            // LLVM-C currently retains machine carriers for this user-only
            // prototype. HighC renders its pointer and needs the union tag.
            if (!Lowered)
              EXPECT_TRUE(Declarations.contains("typedef union Token Token;"))
                  << Text;
            EXPECT_EQ(Text.find("struct Token"), std::string::npos) << Text;
          }
          const std::vector<std::string> Arguments =
              callArguments(Text, C.Function, Callee);
          ASSERT_EQ(Arguments.size(), 1u) << Text;
          EXPECT_NE(Arguments[0].find("arg0"), std::string::npos) << Text;
        }
      }
    }
  }
}

TEST_F(SessionCAPITest, FreeBSDProgramsJoinTheirArchitecturesLibrary) {
  // An ELF program FreeBSD's toolchain brands (its OS ABI byte, and the ABI
  // tag note naming FreeBSD 15.1) joins the FreeBSD library of its
  // architecture, laid out by its data model and record ABI, and no Linux
  // one: struct stat is as large as clang makes it for each target, i386's
  // the smaller by its 32-bit time_t.  Each was built as linux_libc_calls.c
  // says for its Linux sibling, with clang
  // --target=<arch>-unknown-freebsd15.1 and the sysroot of
  // FreeBSD 15.1-RELEASE's base.txz, and lib32.txz for the 32-bit ones.
  struct Program {
    const char *File, *Library, *Model, *ABI;
    int64_t StatSize;
  };
  const Program Programs[] = {
      {"freebsd_libc_calls_x64", "freebsd-x64", "LP64", "itanium", 224},
      {"freebsd_libc_calls_x86", "freebsd-x86", "ILP32", "i386-sysv", 208},
      {"freebsd_libc_calls_arm64", "freebsd-arm64", "LP64", "itanium", 224},
      {"freebsd_libc_calls_arm", "freebsd-arm", "ILP32", "aapcs32", 224},
  };
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  for (const Program &P : Programs) {
    SCOPED_TRACE(P.File);
    std::ifstream Input(Fixtures / P.File, std::ios::binary);
    const std::string Path =
        write(P.File, std::string(std::istreambuf_iterator<char>(Input), {}));
    neverd_session_t FreeBSD = neverd_session_create();
    ASSERT_NE(FreeBSD, nullptr);
    const auto Destroy =
        llvm::make_scope_exit([&] { neverd_session_destroy(FreeBSD); });
    ASSERT_EQ(neverd_session_load(FreeBSD, Path.c_str()), 1)
        << takeString(neverd_last_error(FreeBSD));
    ASSERT_GE(neverd_session_discover_functions(FreeBSD), 0)
        << takeString(neverd_last_error(FreeBSD));
    auto Parsed = llvm::json::parse(
        takeString(neverd_local_types_json(FreeBSD, nullptr)));
    ASSERT_TRUE(static_cast<bool>(Parsed));
    const llvm::json::Object &Types = *Parsed->getAsObject();
    EXPECT_EQ(Types.getString("dataModel"), P.Model);
    EXPECT_EQ(Types.getString("recordABI"), P.ABI);
    const llvm::json::Array *Headers = Types.getArray("headers");
    ASSERT_TRUE(Headers && Headers->size() == 1u);
    EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"), P.Library);
    auto Stat = llvm::json::parse(
        takeString(neverd_local_type_json(FreeBSD, "stat", nullptr)));
    ASSERT_TRUE(static_cast<bool>(Stat));
    EXPECT_EQ(Stat->getAsObject()->getInteger("size"), P.StatSize);

    const int Index = neverd_func_find_by_name(FreeBSD, "Number");
    ASSERT_GE(Index, 0);
    const std::string HighC = takeString(
        neverd_decompile(FreeBSD, neverd_func_entry(FreeBSD, Index)));
    EXPECT_NE(HighC.find("strtol("), std::string::npos) << HighC;
  }
}

TEST_F(SessionCAPITest, DarwinCallsPassWhatLibSystemDeclares) {
  // libSystem declares some routines otherwise than glibc does, and Apple's
  // AArch64 convention passes a variadic routine's named parameters in
  // registers and the rest on the stack: fcntl's command is in x1 and its
  // flags on the stack, and shm_open's mode on the stack.  Each call passes
  // what the code puts in each place, in both C backends.
  struct Call {
    const char *Function, *HighC, *LLVMC;
  };
  const Call Calls[] = {
      {"_SetFlags", "fcntl(arg0, 4, arg1)", "fcntl(arg0, 4, arg1)"},
      {"_Request", "ioctl(arg0, arg1, arg2)", "ioctl(arg0, arg1, "},
      // Named pointer parameters retain the header's character type even
      // though the variadic tail follows Apple's stack convention. LLVMC
      // projects openat's mode to the bounded int variadic carrier.
      {"_OpenAt", "openat(arg0, (char*)(uintptr_t)arg1, 0x201, arg2)",
       "0x201, (int32_t)(uintptr_t)(arg2))"},
      // Preserve the recovered wide carrier in the untyped variadic tail.
      {"_Shared", "shm_open((char*)(uintptr_t)arg0, 0x202, (uint64_t)0x180)",
       "0x202, (uint64_t)(0x180))"},
      // off_t is libSystem's typedef, which the unit does not name: the
      // address passes through void *, which converts to it.
      {"_Send", "sendfile(arg0, arg1, 0, (void*)arg2, 0, 0)",
       "sendfile(arg0, arg1, 0, (void *)(uintptr_t)((uint64_t)arg2), 0, 0)"},
  };
  const auto Fixture = std::filesystem::path(__FILE__).parent_path() / "types" /
                       "fixtures" / "darwin_variadic_calls_arm64";
  std::ifstream Input(Fixture, std::ios::binary);
  const std::string Path =
      write("darwin_variadic_calls_arm64",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  neverd_session_t Darwin = neverd_session_create();
  ASSERT_NE(Darwin, nullptr);
  const auto Destroy =
      llvm::make_scope_exit([&] { neverd_session_destroy(Darwin); });
  ASSERT_EQ(neverd_session_load(Darwin, Path.c_str()), 1)
      << takeString(neverd_last_error(Darwin));
  ASSERT_GE(neverd_session_discover_functions(Darwin), 0)
      << takeString(neverd_last_error(Darwin));
  for (const Call &C : Calls) {
    SCOPED_TRACE(C.Function);
    const int Index = neverd_func_find_by_name(Darwin, C.Function);
    ASSERT_GE(Index, 0);
    const neverd_va_t Entry = neverd_func_entry(Darwin, Index);
    const std::string HighC = takeString(neverd_decompile(Darwin, Entry));
    EXPECT_NE(HighC.find(C.HighC), std::string::npos) << HighC;
    const std::string LLVMC = takeString(neverd_decompile_llvm(Darwin, Entry));
    EXPECT_NE(LLVMC.find(C.LLVMC), std::string::npos) << LLVMC;
    if (std::string_view(C.Function) == "_Send") {
      EXPECT_NE(HighC.find("* arg2) {"), std::string::npos) << HighC;
      EXPECT_NE(LLVMC.find("Send(uint32_t arg0, uint32_t arg1, void* arg2) {"),
                std::string::npos)
          << LLVMC;
    }
  }
}

TEST_F(SessionCAPITest, UefiApplicationsJoinTheirFirmwaresLibrary) {
  // A UEFI application joins its architecture's MdePkg library, and its
  // entry takes the specification's EFI_IMAGE_ENTRY_POINT: the system
  // table it reaches the console and the boot services through is typed,
  // and each call reads the protocol's member, which its records name.
  struct Program {
    const char *File, *Library, *Model, *CallSuffix;
    int64_t SystemTable;
  };
  const Program Programs[] = {
      {"uefi_calls_x64.efi", "uefi-x64", "LLP64", "))(", 120},
      {"uefi_calls_x86.efi", "uefi-x86", "ILP32", "))(", 72},
      {"uefi_calls_arm64.efi", "uefi-arm64", "LLP64", ")))(", 120},
  };
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  for (const Program &P : Programs) {
    SCOPED_TRACE(P.File);
    std::ifstream Input(Fixtures / P.File, std::ios::binary);
    const std::string Path =
        write(P.File, std::string(std::istreambuf_iterator<char>(Input), {}));
    neverd_session_t Uefi = neverd_session_create();
    ASSERT_NE(Uefi, nullptr);
    const auto Destroy =
        llvm::make_scope_exit([&] { neverd_session_destroy(Uefi); });
    ASSERT_EQ(neverd_session_load(Uefi, Path.c_str()), 1)
        << takeString(neverd_last_error(Uefi));
    ASSERT_GE(neverd_session_discover_functions(Uefi), 0)
        << takeString(neverd_last_error(Uefi));
    auto Parsed =
        llvm::json::parse(takeString(neverd_local_types_json(Uefi, nullptr)));
    ASSERT_TRUE(static_cast<bool>(Parsed));
    const llvm::json::Object &Types = *Parsed->getAsObject();
    EXPECT_EQ(Types.getString("dataModel"), P.Model);
    EXPECT_EQ(Types.getString("recordABI"), "microsoft");
    const llvm::json::Array *Headers = Types.getArray("headers");
    ASSERT_TRUE(Headers && Headers->size() == 1u);
    EXPECT_EQ((*Headers)[0].getAsObject()->getString("name"), P.Library);
    auto Table = llvm::json::parse(
        takeString(neverd_local_type_json(Uefi, "EFI_SYSTEM_TABLE", nullptr)));
    ASSERT_TRUE(static_cast<bool>(Table));
    EXPECT_EQ(Table->getAsObject()->getInteger("size"), P.SystemTable);

    const std::string HighC =
        takeString(neverd_decompile(Uefi, neverd_session_entry_addr(Uefi)));
    EXPECT_NE(HighC.find("EFI_STATUS sub_"), std::string::npos) << HighC;
    EXPECT_NE(
        HighC.find("(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE* SystemTable)"),
        std::string::npos)
        << HighC;
    // AArch64 wraps the complete callee to retain raw branch semantics.
    // That extra closing parenthesis is outside the actual argument list.
    const std::string OutputCall =
        std::string("(SystemTable->ConOut->OutputString") + P.CallSuffix;
    const std::string HandleCall =
        std::string("(SystemTable->BootServices->HandleProtocol") +
        P.CallSuffix;
    EXPECT_NE(HighC.find(OutputCall), std::string::npos) << HighC;
    EXPECT_NE(HighC.find(HandleCall), std::string::npos) << HighC;
    EXPECT_EQ(HighC.find("*(void **)(SystemTable->"), std::string::npos)
        << HighC;
    // A call through a member passes the parameters its type declares: on
    // x86 the word the caller pushed to make room on the stack is none.
    // These fixture arguments contain no commas inside a nested expression.
    for (const auto &[Callee, Count] :
         {std::pair{OutputCall, 2u}, std::pair{HandleCall, 3u}}) {
      const auto Begin = HighC.find(Callee);
      ASSERT_NE(Begin, std::string::npos) << HighC;
      const auto Call = HighC.substr(Begin, HighC.find('\n', Begin) - Begin);
      EXPECT_EQ(std::count(Call.begin(), Call.end(), ','), Count - 1) << Call;
      EXPECT_EQ(Call.find("unknown register"), std::string::npos) << Call;
    }
    // The x86 allocation pushes incoming EAX into the later protocol-output
    // slot. Its address escapes to an external body, so the signature alone
    // cannot prove that the saved bytes are unobserved. Keep that diagnostic
    // instead of dropping a real store or inventing an initial value.
    EXPECT_EQ(HighC.find("incoming register has no definition") !=
                  std::string::npos,
              std::string_view(P.File) == "uefi_calls_x86.efi")
        << HighC;
    EXPECT_EQ(HighC.find("unknown register"), std::string::npos) << HighC;
    const std::string LLVMC = takeString(
        neverd_decompile_llvm(Uefi, neverd_session_entry_addr(Uefi)));
    EXPECT_NE(LLVMC.find(OutputCall), std::string::npos) << LLVMC;
  }
}

TEST_F(SessionCAPITest, CallsThroughTypedMembersReadEachPointerOnce) {
  // t->out->write reads t->out, then the slot 8 bytes into what it points
  // to; t->boot->reset the slot t->boot points to.  The member at an
  // address is what the address holds, one load more than the address:
  // printing it where the call reads the address read through the wrong
  // pointer.  The slots print as the members they are.
  std::ifstream Input(std::filesystem::path(__FILE__).parent_path() / "types" /
                          "fixtures" / "member_calls_x64",
                      std::ios::binary);
  const std::string Path =
      write("member_calls_x64",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_GE(neverd_session_discover_functions(Session), 0);
  const int Index = neverd_func_find_by_name(Session, "entry");
  ASSERT_GE(Index, 0);
  const std::string HighC =
      takeString(neverd_decompile(Session, neverd_func_entry(Session, Index)));
  // This address is inside an unnamed read-only range. The function
  // pointer accepts a char pointer without promising to stop at a NUL.
  // The comment identifies the greeting. The operand still points at its bytes.
  EXPECT_NE(HighC.find("const unsigned char g_55C_bytes[3] = \"hi\";"),
            std::string::npos)
      << HighC;
  EXPECT_NE(HighC.find("(t->out->write))(t->out, "
                       "(char*)(uintptr_t)&g_55C_bytes[0] /* \"hi\" */)"),
            std::string::npos)
      << HighC;
  EXPECT_NE(HighC.find("(t->boot->reset))(handle, "), std::string::npos)
      << HighC;
  EXPECT_EQ(HighC.find("*(void **)(t->out)"), std::string::npos) << HighC;
  // LLVM-C reads them so too: it read the table pointer at the member's
  // value, a function's code, and called what the code held there.
  const std::string LLVMC = takeString(
      neverd_decompile_llvm(Session, neverd_func_entry(Session, Index)));
  EXPECT_NE(LLVMC.find("(t->out->write))("), std::string::npos) << LLVMC;
  EXPECT_NE(LLVMC.find("(t->boot->reset))("), std::string::npos) << LLVMC;
  EXPECT_EQ(LLVMC.find("*(void **)(t->out)"), std::string::npos) << LLVMC;
  EXPECT_EQ(LLVMC.find("**(void ***)(t->boot)"), std::string::npos) << LLVMC;
}

TEST_F(SessionCAPIKernelInputs, KernelFunctionsHoldTheRecordsTheyName) {
  const char *Kernel = std::getenv("NEVERD_TYPES_NTOSKRNL");
  const char *PDB = std::getenv("NEVERD_TYPES_NTKRNLMP");
  if (!Kernel || !PDB)
    GTEST_SKIP() << "set NEVERD_TYPES_NTOSKRNL and NEVERD_TYPES_NTKRNLMP to "
                    "ntoskrnl.exe and ntkrnlmp.pdb";
  neverd_session_set_pdb_path(Session, PDB);
  ASSERT_EQ(neverd_session_load(Session, Kernel), 1)
      << takeString(neverd_last_error(Session));
  const auto decompile = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? std::string()
                     : takeString(neverd_decompile(
                           Session, neverd_func_entry(Session, Index)));
  };
  // The unit defines the record whose members it reads, as the local
  // types do, after its includes, and what that holds by value.
  const std::string Dpc = decompile("KeInitializeDpc");
  const size_t Includes = Dpc.find("#include <stdint.h>");
  const size_t Record = Dpc.find("struct _KDPC\n{");
  ASSERT_NE(Record, std::string::npos) << Dpc;
  EXPECT_LT(Includes, Record);
  EXPECT_NE(Dpc.find("struct _SINGLE_LIST_ENTRY\n{"), std::string::npos);
  EXPECT_NE(Dpc.find("static_assert(sizeof(struct _KDPC) == 0x40"),
            std::string::npos);
  // A store to a pointer member takes the member's type; a parameter the
  // prototype types as a pointer stores as its address.
  EXPECT_NE(Dpc.find("Dpc->DeferredRoutine = "
                     "(__typeof__(Dpc->DeferredRoutine))(DeferredRoutine);"),
            std::string::npos)
      << Dpc;
  EXPECT_NE(Dpc.find("Dpc->DpcData = 0;"), std::string::npos);
  // A scalar read of a union in place reads its scalar.
  const auto CreateTime = decompile("PsGetProcessCreateTimeQuadPart");
  EXPECT_NE(CreateTime.find("return Process->CreateTime.QuadPart;"),
            std::string::npos)
      << CreateTime;
  // LLVM-C signs as HighC does, with the prototype's pointers, and stores
  // and returns them as their members' and its result's types.
  const auto llvm = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? std::string()
                     : takeString(neverd_decompile_llvm(
                           Session, neverd_func_entry(Session, Index)));
  };
  const std::string Signature =
      "void KeInitializeDpc(PRKDPC Dpc, PKDEFERRED_ROUTINE DeferredRoutine, "
      "PVOID DeferredContext) {";
  EXPECT_NE(Dpc.find(Signature), std::string::npos);
  const std::string LlvmDpc = llvm("KeInitializeDpc");
  EXPECT_NE(LlvmDpc.find(Signature), std::string::npos) << LlvmDpc;
  const size_t LlvmRecord = LlvmDpc.find("struct _KDPC\n{");
  ASSERT_NE(LlvmRecord, std::string::npos);
  EXPECT_LT(LlvmDpc.find("#include <stdint.h>"), LlvmRecord);
  EXPECT_NE(
      LlvmDpc.find("Dpc->DeferredRoutine = "
                   "(__typeof__(Dpc->DeferredRoutine))(DeferredRoutine);"),
      std::string::npos);
  const auto ProcessId = llvm("PsGetProcessId");
  EXPECT_NE(ProcessId.find("HANDLE PsGetProcessId(PEPROCESS Process) {\n    "
                           "return (HANDLE)Process->UniqueProcessId;"),
            std::string::npos)
      << ProcessId;

  // A member the user renames reads by its new name, in the definition and
  // in the code alike.
  const std::string Renamed = takeString(neverd_local_types_declare(
      Session,
      R"(struct _SINGLE_LIST_ENTRY { struct _SINGLE_LIST_ENTRY *Next; };
         struct _KDPC {
           union { ULONG TargetInfoAsUlong;
                   struct { UCHAR Type; UCHAR Importance;
                            volatile USHORT Number; }; };
           struct _SINGLE_LIST_ENTRY DpcListEntry;
           ULONGLONG ProcessorHistory;
           VOID (*Routine)(struct _KDPC *, VOID *, VOID *, VOID *);
           VOID *DeferredContext; VOID *SystemArgument1;
           VOID *SystemArgument2; VOID *DpcData; };)",
      R"({"language":"c"})"));
  EXPECT_NE(Renamed.find("\"decompilation\":true"), std::string::npos)
      << Renamed << takeString(neverd_last_error(Session));
  const std::string After = decompile("KeInitializeDpc");
  EXPECT_NE(After.find("Dpc->Routine = "), std::string::npos) << After;
  EXPECT_NE(After.find("(*Routine)(struct _KDPC *"), std::string::npos);
  EXPECT_EQ(After.find("DeferredRoutine = "), std::string::npos);
  const std::string LlvmAfter = llvm("KeInitializeDpc");
  EXPECT_NE(LlvmAfter.find("Dpc->Routine = "), std::string::npos) << LlvmAfter;
  EXPECT_NE(LlvmAfter.find("(*Routine)(struct _KDPC *"), std::string::npos);
}

TEST_F(SessionCAPITest, PDBReferenceNamesTheCopyALoadFinds) {
  const auto Fixtures = std::filesystem::path(__FILE__).parent_path() /
                        "safety" / "fixtures" / "binaries";
  std::ifstream Input(Fixtures / "safety_cases_pe_x64.exe", std::ios::binary);
  const std::string Exe =
      write("app.exe", std::string(std::istreambuf_iterator<char>(Input), {}));
  const auto Directory = std::filesystem::path(Exe).parent_path();
  const auto Store = Directory / "store";
  const std::string Search =
      "srv*" + Store.string() + "*https://symbols.invalid/download/";
  const auto Reference = [&] {
    auto Parsed = llvm::json::parse(
        takeString(neverd_pdb_reference_json(Exe.c_str(), Search.c_str())));
    EXPECT_TRUE(static_cast<bool>(Parsed));
    const auto *PDB =
        Parsed ? Parsed->getAsObject()->getObject("pdb") : nullptr;
    return PDB ? llvm::json::Object(*PDB) : llvm::json::Object();
  };

  // Nothing on this computer: the server, and where its store keeps the PDB.
  auto PDB = Reference();
  EXPECT_EQ(PDB.getString("file"), "safety_cases_pe_x64.pdb");
  const std::string Key = PDB.getString("key").value_or("").str();
  EXPECT_EQ(Key, "A71CAF3BFD8819D84C4C44205044422E1");
  EXPECT_EQ(PDB.get("found")->kind(), llvm::json::Value::Null);
  const auto Stored =
      Store / "safety_cases_pe_x64.pdb" / Key / "safety_cases_pe_x64.pdb";
  const auto *Servers = PDB.getArray("servers");
  ASSERT_TRUE(Servers && Servers->size() == 1);
  const auto *Server = (*Servers)[0].getAsObject();
  EXPECT_EQ(Server->getString("url"),
            "https://symbols.invalid/download/safety_cases_pe_x64.pdb/" + Key +
                "/safety_cases_pe_x64.pdb");
  EXPECT_EQ(Server->getString("path"), Stored.string());

  // A PDB of another build beside the input is named, never taken.
  std::filesystem::copy_file(Fixtures / "safety_cases_pe_arm64.pdb",
                             Directory / "safety_cases_pe_x64.pdb");
  PDB = Reference();
  EXPECT_EQ(PDB.get("found")->kind(), llvm::json::Value::Null);
  const auto *Rejected = PDB.getArray("rejected");
  ASSERT_TRUE(Rejected && Rejected->size() == 1);
  EXPECT_EQ((*Rejected)[0].getAsObject()->getString("location"), "beside");
  EXPECT_EQ((*Rejected)[0].getAsObject()->getString("reason"), "mismatch");

  // The matching PDB in the store is the one a load finds, unless the PDB
  // search is off.
  std::filesystem::create_directories(Stored.parent_path());
  std::filesystem::copy_file(Fixtures / "safety_cases_pe_x64.pdb", Stored);
  PDB = Reference();
  const auto *Found = PDB.getObject("found");
  ASSERT_TRUE(Found);
  EXPECT_EQ(Found->getString("location"), "store");
  EXPECT_EQ(Found->getString("path"), Stored.string());
  neverd_session_set_symbol_path(Session, Search.c_str());
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "pdb");
  EXPECT_EQ(takeString(neverd_session_debug_info_path(Session)),
            Stored.string());
  neverd_session_set_pdb_search(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "none");

  // An input that is no PE names no PDB.
  const std::string Text = write("notes.txt", "plain text");
  EXPECT_EQ(takeString(neverd_pdb_reference_json(Text.c_str(), nullptr)),
            "{\"pdb\":null}");
}

TEST_F(SessionCAPITest, DWARFReferenceNamesWhatALoadReads) {
  const auto Fixtures = std::filesystem::path(__FILE__).parent_path() /
                        "safety" / "fixtures" / "binaries";
  const auto read = [&](const char *Name) {
    std::ifstream Input(Fixtures / Name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(Input), {});
  };
  const std::string Image = write("app", read("safety_cases_elf_x64"));
  const auto Reference = [](const std::string &Path) {
    auto Parsed = llvm::json::parse(
        takeString(neverd_dwarf_reference_json(Path.c_str())));
    EXPECT_TRUE(static_cast<bool>(Parsed));
    return Parsed ? llvm::json::Object(*Parsed->getAsObject())
                  : llvm::json::Object();
  };

  // The image's own sections, by the absolute path a frontend keeps.
  const auto Answer = Reference(Image);
  const auto *DWARF = Answer.getObject("dwarf");
  ASSERT_TRUE(DWARF);
  EXPECT_EQ(DWARF->getString("location"), "input");
  EXPECT_EQ(DWARF->getString("path"),
            std::filesystem::absolute(Image).string());
  ASSERT_EQ(neverd_session_load(Session, Image.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "dwarf");

  // Declined, the DWARF stays unread while the map beside the image loads.
  write("app.map", read("safety_cases_elf_x64.map"));
  neverd_session_set_dwarf_search(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Image.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "map");

  // Neither a file that is no ELF or Mach-O nor a missing one has DWARF.
  const std::string Text = write("notes.txt", "plain text");
  EXPECT_EQ(takeString(neverd_dwarf_reference_json(Text.c_str())),
            "{\"dwarf\":null}");
  const auto Missing = Reference(Image + ".missing");
  EXPECT_EQ(Answer.get("error"), nullptr);
  EXPECT_EQ(Missing.get("dwarf")->kind(), llvm::json::Value::Null);
  EXPECT_TRUE(Missing.getString("error"));
}

/// The name the session's function list gives \p Entry; empty when it lists
/// none there.
std::string functionNameAt(neverd_session_t Session, neverd_va_t Entry) {
  for (int Index = 0, Count = neverd_func_count(Session); Index < Count;
       ++Index)
    if (neverd_func_entry(Session, Index) == Entry)
      return takeString(neverd_func_name(Session, Index));
  return {};
}

/// The kinds of the files a session read its debug information from.
std::vector<std::string> debugFileKinds(neverd_session_t Session) {
  std::vector<std::string> Kinds;
  auto Parsed =
      llvm::json::parse(takeString(neverd_session_debug_info_json(Session)));
  EXPECT_TRUE(static_cast<bool>(Parsed)) << llvm::toString(Parsed.takeError());
  if (Parsed)
    if (const auto *Files = Parsed->getAsObject()->getArray("files"))
      for (const auto &File : *Files)
        Kinds.push_back(File.getAsObject()->getString("kind")->str());
  return Kinds;
}

// The workbench loads a PDB the user accepted after the image, with the
// open's own PDB search off.  The MAP beside the image loaded with it, and
// the PDB's names must still replace the MAP's, as a load that named the PDB
// would have it.
TEST_F(SessionCAPITest, DebugFilesLoadedAfterTheImageRankAsALoadWouldRankThem) {
  const auto Fixtures = std::filesystem::path(__FILE__).parent_path() /
                        "safety" / "fixtures" / "binaries";
  const auto read = [&](const char *Name) {
    std::ifstream Input(Fixtures / Name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(Input), {});
  };
  const std::string Image =
      write("safety_cases_pe_x64.exe", read("safety_cases_pe_x64.exe"));
  const std::string PDB =
      write("safety_cases_pe_x64.pdb", read("safety_cases_pe_x64.pdb"));
  std::string Map = read("safety_cases_pe_x64.exe.map");
  const std::string MainRow = "                 main";
  ASSERT_NE(Map.find(MainRow), std::string::npos);
  Map.replace(Map.find(MainRow), MainRow.size(),
              "                 map_says_main");
  const std::string MapPath = write("safety_cases_pe_x64.exe.map", Map);
  constexpr neverd_va_t Main = 0x140001250;

  neverd_session_set_pdb_search(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Image.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "map");
  EXPECT_EQ(functionNameAt(Session, Main), "map_says_main");

  ASSERT_EQ(neverd_session_load_pdb(Session, PDB.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "pdb");
  EXPECT_EQ(functionNameAt(Session, Main), "main");
  EXPECT_EQ(debugFileKinds(Session), std::vector<std::string>{"pdb"});

  // A MAP loaded after the PDB fills only what the PDB leaves unnamed.
  ASSERT_EQ(neverd_session_load_map(Session, MapPath.c_str(), 0), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "pdb");
  EXPECT_EQ(functionNameAt(Session, Main), "main");
  EXPECT_EQ(debugFileKinds(Session), (std::vector<std::string>{"pdb", "map"}));
  EXPECT_EQ(neverd_session_load_map(Session, MapPath.c_str(), 2), 0);

  // Declined, the MAP beside the image stays unread.
  neverd_session_set_pdb_search(Session, 0);
  neverd_session_set_pdb_path(Session, nullptr);
  neverd_session_set_map_path(Session, nullptr);
  neverd_session_set_map_search(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Image.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "none");
  EXPECT_TRUE(debugFileKinds(Session).empty());
}

TEST_F(SessionCAPITest, MapReferenceNamesWhatALoadReadsAndHowItHolds) {
  const auto Fixtures = std::filesystem::path(__FILE__).parent_path() /
                        "safety" / "fixtures" / "binaries";
  const auto read = [&](const char *Name) {
    std::ifstream Input(Fixtures / Name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(Input), {});
  };
  const auto reference = [](const std::string &Path) {
    auto Parsed =
        llvm::json::parse(takeString(neverd_map_reference_json(Path.c_str())));
    EXPECT_TRUE(static_cast<bool>(Parsed))
        << llvm::toString(Parsed.takeError());
    return Parsed ? llvm::json::Object(*Parsed->getAsObject())
                  : llvm::json::Object();
  };
  const std::string Image = write("app", read("safety_cases_elf_x64"));
  EXPECT_EQ(takeString(neverd_map_reference_json(Image.c_str())),
            "{\"map\":null}");

  std::string Text = read("safety_cases_elf_x64.map");
  write("app.map", Text);
  auto Answer = reference(Image);
  const auto *Map = Answer.getObject("map");
  ASSERT_TRUE(Map);
  EXPECT_EQ(Map->getString("path"),
            std::filesystem::absolute(Directory / "app.map").string());
  EXPECT_EQ(Map->getString("dialect"), "ld.lld");
  EXPECT_EQ(Map->getString("match"), "consistent");
  EXPECT_GT(Map->getInteger("functions").value_or(0), 0);
  EXPECT_EQ(Map->getInteger("outside"), 0);
  ASSERT_TRUE(Map->getArray("names"));
  EXPECT_FALSE(Map->getArray("names")->empty());
  EXPECT_EQ(Map->get("reason"), nullptr);

  // A MAP of another layout says where it differs.
  const std::string Row = "1a70             1a70      351    16 .text";
  ASSERT_NE(Text.find(Row), std::string::npos);
  Text.replace(Text.find(Row), Row.size(),
               "1a70             1a70      352    16 .text");
  write("app.map", Text);
  Answer = reference(Image);
  Map = Answer.getObject("map");
  ASSERT_TRUE(Map);
  EXPECT_EQ(Map->getString("match"), "mismatch");
  EXPECT_EQ(Map->getString("reason"), "section");
  const auto *Section = Map->getObject("section");
  ASSERT_TRUE(Section);
  EXPECT_EQ(Section->getString("name"), ".text");
  EXPECT_EQ(Section->getObject("map")->getString("size"), "0x352");
  EXPECT_EQ(Section->getObject("image")->getString("size"), "0x351");

  // The loaded image answers the same about a MAP chosen for it, and the
  // load leaves the mismatched one beside it unread.
  neverd_session_set_dwarf_search(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Image.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "none");
  auto Inspected = llvm::json::parse(takeString(neverd_session_inspect_map_json(
      Session, (Directory / "app.map").string().c_str())));
  ASSERT_TRUE(static_cast<bool>(Inspected));
  EXPECT_EQ(Inspected->getAsObject()->getString("match"), "mismatch");
  EXPECT_EQ(neverd_session_load_map(
                Session, (Directory / "app.map").string().c_str(), 0),
            0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("another build"),
            std::string::npos);
  ASSERT_EQ(neverd_session_load_map(
                Session, (Directory / "app.map").string().c_str(), 1),
            1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "map");

  const std::string Missing = (Directory / "absent").string();
  EXPECT_NE(reference(Missing).getString("error"), std::nullopt);
}

TEST_F(SessionCAPITest, ADWARFFileLoadedAfterTheImageNamesItsFunctions) {
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "debug" / "fixtures";
  const auto read = [&](const char *Name) {
    std::ifstream Input(Fixtures / Name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(Input), {});
  };
  const std::string Image = write("image.so", read("companion.so"));
  const std::string Companion =
      write("elsewhere.debug", read("companion.so.debug"));
  ASSERT_EQ(neverd_session_load(Session, Image.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_session_load_dwarf(Session, Companion.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), "dwarf");
  EXPECT_EQ(takeString(neverd_session_debug_info_path(Session)), Companion);
  bool Named = false;
  for (int Index = 0, Count = neverd_func_count(Session); Index < Count;
       ++Index)
    Named |= takeString(neverd_func_name(Session, Index)) == "named_by_dwarf";
  EXPECT_TRUE(Named);

  // The next load reads it again by the path named for it.
  neverd_session_set_dwarf_path(Session, Companion.c_str());
  ASSERT_EQ(neverd_session_load(Session, Image.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_debug_info_path(Session)), Companion);
  neverd_session_set_dwarf_path(Session,
                                (Directory / "absent").string().c_str());
  EXPECT_EQ(neverd_session_load(Session, Image.c_str()), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("DWARF file not found"),
            std::string::npos);
  neverd_session_set_dwarf_path(Session, nullptr);
}

TEST_F(SessionCAPITest, SymbolTableReferenceNamesWhatADeclinedLoadSkips) {
  const auto Fixtures = std::filesystem::path(__FILE__).parent_path() /
                        "safety" / "fixtures" / "binaries";
  std::ifstream Input(Fixtures / "safety_cases_elf_x64", std::ios::binary);
  std::string Bytes(std::istreambuf_iterator<char>(Input), {});
  const std::string Image = write("app", Bytes);
  // The same image with its .symtab turned into plain bytes, as if stripped.
  using ELFT = llvm::object::ELF64LE;
  ELFT::Ehdr Header;
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  for (unsigned Index = 0; Index < Header.e_shnum; ++Index) {
    ELFT::Shdr Section;
    const size_t At = Header.e_shoff + Index * Header.e_shentsize;
    std::memcpy(&Section, Bytes.data() + At, sizeof(Section));
    if (Section.sh_type == llvm::ELF::SHT_SYMTAB) {
      Section.sh_type = llvm::ELF::SHT_PROGBITS;
      std::memcpy(Bytes.data() + At, &Section, sizeof(Section));
    }
  }
  const std::string Stripped = write("stripped", Bytes);

  auto Parsed = llvm::json::parse(
      takeString(neverd_symbol_table_reference_json(Image.c_str())));
  ASSERT_TRUE(static_cast<bool>(Parsed)) << llvm::toString(Parsed.takeError());
  const auto *Table = Parsed->getAsObject()->getObject("symbols");
  ASSERT_TRUE(Table);
  EXPECT_EQ(Table->getString("table"), ".symtab");
  EXPECT_GT(Table->getInteger("count").value_or(0), 0);
  const auto *Offered = Table->getArray("names");
  ASSERT_TRUE(Offered && !Offered->empty());
  EXPECT_EQ(takeString(neverd_symbol_table_reference_json(Stripped.c_str())),
            "{\"symbols\":null}");

  const auto symbolNames = [&](const std::string &Path, int Table) {
    neverd_session_set_symbol_table(Session, Table);
    EXPECT_EQ(neverd_session_load(Session, Path.c_str()), 1)
        << takeString(neverd_last_error(Session));
    std::set<std::string> Names;
    auto Rows = llvm::json::parse(takeString(neverd_symbols_json(Session)));
    EXPECT_TRUE(static_cast<bool>(Rows)) << llvm::toString(Rows.takeError());
    if (Rows && Rows->getAsArray())
      for (const auto &Row : *Rows->getAsArray())
        Names.insert(Row.getAsObject()->getString("name")->str());
    return Names;
  };
  // Read, the table names what it offers; declined, the image reads as the
  // copy without the table does, which lacks names the table held.
  const auto Read = symbolNames(Image, 1);
  for (const auto &Name : *Offered)
    EXPECT_TRUE(Read.count(Name.getAsString()->str()))
        << Name.getAsString()->str();
  const auto Declined = symbolNames(Image, 0);
  EXPECT_EQ(Declined, symbolNames(Stripped, 1));
  EXPECT_LT(Declined.size(), Read.size());
  for (const auto &Name : Declined)
    EXPECT_TRUE(Read.count(Name)) << Name;

  // A file of no format has no table, and a missing one says why.
  const std::string Text = write("notes.txt", "plain text");
  EXPECT_EQ(takeString(neverd_symbol_table_reference_json(Text.c_str())),
            "{\"symbols\":null}");
  auto Missing = llvm::json::parse(takeString(
      neverd_symbol_table_reference_json((Image + ".missing").c_str())));
  ASSERT_TRUE(static_cast<bool>(Missing));
  EXPECT_TRUE(Missing->getAsObject()->getString("error"));
}

TEST_F(SessionCAPITest, CachedAnalysisFailuresRetainTheirDiagnostic) {
  const std::string Path = write("requires-shanghai.evm", "5f00");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_EQ(neverd_evm_set_hardfork(Session, "london"), 1);
  ASSERT_EQ(neverd_session_analyze(Session), 0);
  const std::string Diagnostic = takeString(neverd_last_error(Session));
  ASSERT_NE(Diagnostic.find("inactive opcode"), std::string::npos);

  using TextQuery = const char *(*)(neverd_session_t, neverd_va_t);
  const std::array<TextQuery, 6> Queries{
      neverd_decompile, neverd_decompile_llvm, neverd_ir_low,
      neverd_ir_med,    neverd_ir_high,        neverd_ir_llvm};
  for (size_t Index = 0; Index < Queries.size(); ++Index) {
    SCOPED_TRACE(Index);
    EXPECT_TRUE(takeString(Queries[Index](Session, 0)).empty());
    EXPECT_EQ(takeString(neverd_last_error(Session)), Diagnostic);
    EXPECT_EQ(neverd_session_analyze(Session), 0);
    EXPECT_EQ(takeString(neverd_last_error(Session)), Diagnostic);
  }
  EXPECT_TRUE(takeString(neverd_decompile_llvm_ex(Session, 0, 1)).empty());
  EXPECT_EQ(takeString(neverd_last_error(Session)), Diagnostic);

  ASSERT_EQ(neverd_evm_set_hardfork(Session, "shanghai"), 1);
  EXPECT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_FALSE(takeString(neverd_ir_low(Session, 0)).empty());
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(SessionCAPITest, ASettingThatStaysKeepsTheAnalysis) {
  const std::string Path = write("store.evm", "6001600055");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_EQ(neverd_evm_set_hardfork(Session, "london"), 1);
  neverd_evm_set_strict(Session, 1);
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  const auto &State = *neverd::sdk::toSession(Session);
  ASSERT_TRUE(State.PipeRan);

  // As the command line does, which states every setting.
  ASSERT_EQ(neverd_evm_set_hardfork(Session, "london"), 1);
  neverd_evm_set_strict(Session, 1);
  EXPECT_TRUE(State.PipeRan);

  neverd_evm_set_strict(Session, 0);
  EXPECT_FALSE(State.PipeRan);
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_evm_set_hardfork(Session, "shanghai"), 1);
  EXPECT_FALSE(State.PipeRan);
}

TEST_F(SessionCAPITest, FailedFirstLoadLeavesSessionUnloadedAndRetryable) {
  const std::string Path = write("input.evm", "6001600055");
  const std::string Missing = (Directory / "absent.map").string();
  neverd_session_set_map_path(Session, Missing.c_str());
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 0);
  EXPECT_EQ(neverd_session_is_loaded(Session), 0);
  EXPECT_EQ(neverd_func_count(Session), 0);
  EXPECT_TRUE(takeString(neverd_session_file_path(Session)).empty());
  EXPECT_TRUE(takeString(neverd_ir_low(Session, 0)).empty());
  EXPECT_EQ(takeString(neverd_last_error(Session)), "no binary loaded");

  neverd_session_set_map_path(Session, nullptr);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_FALSE(takeString(neverd_ir_low(Session, 0)).empty());
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(SessionCAPITest, SuccessfulReloadReplacesAnalysisAndPerImageEdits) {
  const std::string Original = write("original.evm", "6001600055");
  const std::string Replacement = write("replacement.evm", "6002600055");
  ASSERT_EQ(neverd_session_load(Session, Original.c_str()), 1);
  const std::string OriginalIR = takeString(neverd_ir_llvm(Session, 0));
  ASSERT_FALSE(OriginalIR.empty());
  neverd_annotation_set(Session, 0, "old comment");
  ASSERT_EQ(neverd_rename_func(Session, "evm_entry", "old_name"), 0);

  ASSERT_EQ(neverd_session_load(Session, Replacement.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_file_path(Session)), Replacement);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "evm_entry");
  EXPECT_EQ(takeString(neverd_annotations_json(Session)), "[]");
  EXPECT_EQ(takeString(neverd_renames_json(Session)), "[]");
  std::array<unsigned char, 2> Bytes{};
  EXPECT_EQ(neverd_read_bytes(Session, 0, Bytes.data(), Bytes.size()), 2);
  EXPECT_EQ(Bytes[1], 2);
  const std::string ReplacementIR = takeString(neverd_ir_llvm(Session, 0));
  ASSERT_FALSE(ReplacementIR.empty());
  EXPECT_NE(ReplacementIR, OriginalIR);
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(SessionCAPITest, FailedNativeReloadPreservesDecoderAndDebugSelection) {
  const std::string Original = write("x86_64.elf", makeNativeELF(false));
  const std::string Replacement = write("aarch64.elf", makeNativeELF(true));
  const std::string Map =
      write("selected.map", "VMA LMA Size Align Out In Symbol\n"
                            "00400078 00400078 00000006 1 .text\n"
                            "00400078 00400078 00000006 1 reviewed_function\n");
  neverd_session_set_map_path(Session, Map.c_str());
  ASSERT_EQ(neverd_session_load(Session, Original.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const neverd_va_t Entry = neverd_session_entry_addr(Session);
  const std::string Disassembly =
      takeString(neverd_disasm_json(Session, Entry, 2));
  ASSERT_NE(Disassembly.find("eax"), std::string::npos) << Disassembly;
  const std::string DebugKind =
      takeString(neverd_session_debug_info_kind(Session));
  const std::string DebugPath =
      takeString(neverd_session_debug_info_path(Session));
  ASSERT_EQ(DebugKind, "map");
  ASSERT_EQ(DebugPath, Map);
  const std::string Missing = (Directory / "absent.map").string();
  neverd_session_set_map_path(Session, Missing.c_str());
  ASSERT_EQ(neverd_session_load(Session, Replacement.c_str()), 0);
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "x86_64");
  EXPECT_EQ(takeString(neverd_session_debug_info_kind(Session)), DebugKind);
  EXPECT_EQ(takeString(neverd_session_debug_info_path(Session)), DebugPath);
  EXPECT_EQ(takeString(neverd_disasm_json(Session, Entry, 2)), Disassembly);

  neverd_session_set_map_path(Session, nullptr);
  ASSERT_EQ(neverd_session_load(Session, Replacement.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_session_arch_name(Session)), "aarch64");
  const std::string NewDisassembly =
      takeString(neverd_disasm_json(Session, Entry, 2));
  EXPECT_NE(NewDisassembly.find("w0"), std::string::npos) << NewDisassembly;
  EXPECT_NE(NewDisassembly, Disassembly);
}

TEST_F(SessionCAPITest, NativeTextDisassemblyUsesCurrentRecoveredFunctionView) {
  for (bool AArch64 : {false, true}) {
    for (bool Lazy : {false, true}) {
      SCOPED_TRACE(AArch64 ? "aarch64" : "x86_64");
      SCOPED_TRACE(Lazy ? "lazy analysis" : "explicit analysis");
      const std::string Tail =
          AArch64 ? std::string("\x1f\x20\x03\xd5\x1f\x20\x03\xd5", 8)
                  : std::string("\x90\x90", 2);
      const std::string Path =
          write((std::string("text-recovered-") + (AArch64 ? "arm-" : "x86-") +
                 (Lazy ? "lazy.elf" : "explicit.elf")),
                makeNativeELF(AArch64, 0x400000, Tail));
      ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
      const neverd_va_t Entry = neverd_session_entry_addr(Session);
      if (Lazy)
        ASSERT_FALSE(takeString(neverd_ir_low(Session, Entry)).empty());
      else
        ASSERT_EQ(neverd_session_analyze(Session), 1);
      const std::string Address = "0x" + llvm::utohexstr(Entry);
      // Text must synchronize recovery before any function-list query does.
      const std::string ByAddress =
          takeString(neverd_disasm_text(Session, Address.c_str(), 0));
      ASSERT_FALSE(ByAddress.empty());
      EXPECT_EQ(std::count(ByAddress.begin(), ByAddress.end(), '\n'), 3);
      const int Index = neverd_func_find_by_addr(Session, Entry);
      ASSERT_GE(Index, 0);
      const std::string Name = takeString(neverd_func_name(Session, Index));
      const std::string Header = "; " + Name + " (" + Address + ", " +
                                 std::to_string(AArch64 ? 8 : 6) + " bytes)\n";
      EXPECT_EQ(ByAddress.substr(0, Header.size()), Header);
      EXPECT_EQ(takeString(neverd_disasm_text(Session, Name.c_str(), 0)),
                ByAddress);
      ASSERT_EQ(neverd_rename_func(Session, Name.c_str(), "reviewed_text"), 0);
      const std::string Renamed =
          takeString(neverd_disasm_text(Session, "reviewed_text", 0));
      ASSERT_FALSE(Renamed.empty());
      EXPECT_EQ(Renamed.find("; reviewed_text ("), 0u);
      EXPECT_EQ(std::count(Renamed.begin(), Renamed.end(), '\n'), 3);
      EXPECT_EQ(takeString(neverd_disasm_text(Session, Address.c_str(), 0)),
                Renamed);
    }
  }
}

TEST_F(SessionCAPITest, NativeTextDisassemblyPreservesLoaderNameFallback) {
  const std::string Path = write("text-named.elf", makeNamedNativeELF("entry"));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const std::string Original =
      takeString(neverd_disasm_text(Session, "entry", 0));
  ASSERT_FALSE(Original.empty());
  EXPECT_EQ(Original.find("; entry ("), 0u);
  ASSERT_EQ(neverd_rename_func(Session, "entry", "reviewed_entry"), 0);
  const std::string Renamed =
      takeString(neverd_disasm_text(Session, "reviewed_entry", 0));
  ASSERT_FALSE(Renamed.empty());
  EXPECT_EQ(Renamed.find("; reviewed_entry ("), 0u);
  EXPECT_EQ(takeString(neverd_disasm_text(Session, "entry", 0)), Original);
}

TEST_F(SessionCAPITest, NativeAnalysisPublishesRecoveredFunctions) {
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64 ? "aarch64" : "x86_64");
    const std::string Path =
        write(AArch64 ? "recovered-arm.elf" : "recovered-x86.elf",
              makeNativeELF(AArch64));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const neverd_va_t Entry = neverd_session_entry_addr(Session);
    // Listing loader symbols must keep the inexpensive, unanalyzed path.
    EXPECT_EQ(neverd_func_count(Session), 0);
    ASSERT_EQ(neverd_session_analyze(Session), 1)
        << takeString(neverd_last_error(Session));
    ASSERT_EQ(neverd_func_count(Session), 1);
    const int Index = neverd_func_find_by_addr(Session, Entry);
    ASSERT_GE(Index, 0);
    EXPECT_EQ(neverd_func_entry(Session, Index), Entry);
    EXPECT_EQ(neverd_func_size(Session, Index), AArch64 ? 8 : 6);
    const std::string Name = takeString(neverd_func_name(Session, Index));
    EXPECT_FALSE(Name.empty());
    EXPECT_EQ(neverd_func_find_by_name(Session, Name.c_str()), Index);
    const std::string Resolved =
        takeString(neverd_resolve_addr(Session, Entry));
    auto Parsed = llvm::json::parse(Resolved);
    ASSERT_TRUE(static_cast<bool>(Parsed)) << Resolved;
    ASSERT_NE(Parsed->getAsObject(), nullptr);
    EXPECT_EQ(Parsed->getAsObject()->getString("type"), "function");
    ASSERT_EQ(neverd_session_analyze(Session), 1);
    EXPECT_EQ(neverd_func_count(Session), 1);
  }
}

TEST_F(SessionCAPITest, ListingAndLLVMNotesChooseTheFirstExactAlias) {
#if !defined(__linux__)
  GTEST_SKIP() << "reads the engine's internal function list";
#else
  auto &State = *neverd::sdk::toSession(Session);
  State.Functions = {
      {0x2000, 0, "first"}, {0x2000, 8, "second"}, {0x2010, 8, "third"}};
  State.functionListChanged();
  EXPECT_EQ(State.listedFunctionAt(0x2000), &State.Functions.front());
  EXPECT_EQ(State.listedFunctionAt(0x2001), nullptr);
  EXPECT_EQ(State.listedFunctionAt(0x2011), nullptr);
  EXPECT_FALSE(State.EntryIndex);

  // An edit can change the order and alias preference in place.
  std::swap(State.Functions.front(), State.Functions.back());
  State.functionListChanged();
  EXPECT_EQ(State.listedFunctionAt(0x2000), &State.Functions[1]);
  EXPECT_EQ(State.listedFunctionAt(0x2010), &State.Functions.front());
  EXPECT_EQ(State.listedFunctionAt(0x2001), nullptr);
  std::swap(State.Functions.front(), State.Functions.back());
  State.functionListChanged();
  EXPECT_EQ(State.listedFunctionAt(0x2000), &State.Functions.front());
#endif
}

TEST_F(SessionCAPITest, MachOFunctionLookupAcceptsOneABIDecoration) {
  for (bool AArch64 : {false, true}) {
    for (const std::string Name : {"_entry", "__entry"}) {
      SCOPED_TRACE(AArch64);
      SCOPED_TRACE(Name);
      const std::string Path =
          write("named.macho", makeObservedMachO(AArch64, Name));
      ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
      const int Index = neverd_func_find_by_name(Session, Name.c_str());
      ASSERT_GE(Index, 0);
      EXPECT_EQ(takeString(neverd_func_name(Session, Index)), Name);
      EXPECT_EQ(neverd_func_find_by_name(Session, Name.c_str() + 1), Index);
      const std::string Disassembly =
          takeString(neverd_disasm_text(Session, Name.c_str(), 0));
      ASSERT_FALSE(Disassembly.empty());
      EXPECT_EQ(takeString(neverd_disasm_text(Session, Name.c_str() + 1, 0)),
                Disassembly);
      EXPECT_EQ(neverd_func_find_by_name(Session, ("_" + Name).c_str()), -1);
      EXPECT_EQ(neverd_func_find_by_name(Session, ""), -1);
      if (Name == "__entry")
        EXPECT_EQ(neverd_func_find_by_name(Session, "entry"), -1);
    }
  }
}

TEST_F(SessionCAPITest, MachOFunctionLookupPrefersExactNamesAndExports) {
  const std::string Path =
      write("lookup.macho", makeObservedMachO(false, "_entry"));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  const neverd_va_t Entry = neverd_session_entry_addr(Session);
  State.Functions = {{Entry, 6, "_entry"}, {Entry + 0x20, 6, "entry"}};
  State.Img.Exports.clear();
  State.functionListChanged();
  EXPECT_EQ(neverd_func_find_by_name(Session, "entry"), 1);
  EXPECT_EQ(neverd_func_find_by_name(Session, "_entry"), 0);

  State.Functions[1].Name = "other";
  State.Img.Exports = {{"entry", 0, Entry + 0x20},
                       {"_alias", 0, Entry + 0x20},
                       {"_entry", 0, Entry + 0x20}};
  State.functionListChanged();
  EXPECT_EQ(neverd_func_find_by_name(Session, "entry"), 1);
  EXPECT_EQ(neverd_func_find_by_name(Session, "alias"), 1);
  EXPECT_EQ(neverd_func_find_by_name(Session, "_entry"), 0);

  State.Img.Exports.clear();
  State.Functions[0].Name = "_renamed";
  State.functionListChanged();
  EXPECT_EQ(neverd_func_find_by_name(Session, "entry"), -1);
  EXPECT_EQ(neverd_func_find_by_name(Session, "alias"), -1);
  EXPECT_EQ(neverd_func_find_by_name(Session, "renamed"), 0);
}

TEST_F(SessionCAPITest, ELFFunctionLookupKeepsLeadingUnderscores) {
  const std::string Path = write("named.elf", makeNamedNativeELF("_entry"));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  EXPECT_GE(neverd_func_find_by_name(Session, "_entry"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, "entry"), -1);
  EXPECT_EQ(neverd_func_find_by_name(Session, "__entry"), -1);
  EXPECT_TRUE(takeString(neverd_disasm_text(Session, "entry", 0)).empty());
}

TEST_F(SessionCAPITest, LazyNativeAnalysisRetainsRecoveredNamesAcrossReload) {
  const std::string Path = write("recovered.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const neverd_va_t Entry = neverd_session_entry_addr(Session);
  ASSERT_FALSE(takeString(neverd_ir_low(Session, Entry)).empty());
  const int Index = neverd_func_find_by_addr(Session, Entry);
  ASSERT_GE(Index, 0);
  const std::string Original = takeString(neverd_func_name(Session, Index));
  ASSERT_EQ(neverd_rename_func(Session, Original.c_str(), "reviewed_entry"), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(neverd_func_find_by_name(Session, "reviewed_entry"), Index);

  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  EXPECT_EQ(neverd_func_count(Session), 0);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  EXPECT_EQ(neverd_func_count(Session), 1);
  const int Reloaded = neverd_func_find_by_addr(Session, Entry);
  ASSERT_GE(Reloaded, 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, Reloaded)), "reviewed_entry");
  EXPECT_NE(takeString(neverd_renames_json(Session)).find(Original),
            std::string::npos);

  const std::string Replacement =
      write("replacement.elf", makeNativeELF(true, 0x800000));
  ASSERT_EQ(neverd_session_load(Session, Replacement.c_str()), 1);
  EXPECT_EQ(neverd_func_count(Session), 0);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  EXPECT_EQ(neverd_func_count(Session), 1);
  EXPECT_EQ(neverd_func_find_by_addr(Session, Entry), -1);
  EXPECT_EQ(neverd_func_find_by_name(Session, "reviewed_entry"), -1);
}

TEST_F(SessionCAPITest, OnlyARequestedRestrictionOutlivesALoad) {
  const std::string Path = write("selection.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const neverd_va_t Entry = neverd_session_entry_addr(Session);
  auto &State = *neverd::sdk::toSession(Session);

  // A query's selection belongs to the image it read.
  ASSERT_FALSE(takeString(neverd_ir_low(Session, Entry)).empty());
  EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Entry});
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  EXPECT_TRUE(State.OnlyFunctionEntries.empty());

  // A failed load publishes nothing, so the current selection still stands.
  ASSERT_FALSE(takeString(neverd_ir_low(Session, Entry)).empty());
  const std::string Missing = Path + ".missing";
  ASSERT_EQ(neverd_session_load(Session, Missing.c_str()), 0);
  EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Entry});

  // A requested restriction stays until it is cleared, whatever is selected.
  neverd_session_restrict_function(Session, Entry);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Entry});
  neverd::sdk::SessionTestAccess::selectFunction(State, Entry + 1);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Entry});

  neverd_session_restrict_function(Session, 0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  EXPECT_TRUE(State.OnlyFunctionEntries.empty());
}

TEST_F(SessionCAPITest, NativeDisassemblyUsesRecoveredExtentAfterLazyAnalysis) {
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64 ? "aarch64" : "x86_64");
    // Two executable NOPs follow the return, outside the recovered body. The
    // segment boundary alone must not make an unclipped decoder look correct.
    const std::string Tail =
        AArch64 ? std::string("\x1f\x20\x03\xd5\x1f\x20\x03\xd5", 8)
                : std::string("\x90\x90", 2);
    const std::string Path =
        write(AArch64 ? "extent-arm.elf" : "extent-x86.elf",
              makeNativeELF(AArch64, 0x400000, Tail));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const neverd_va_t Entry = neverd_session_entry_addr(Session);
    const uint64_t FunctionSize = AArch64 ? 8 : 6;
    const uint64_t ReturnOffset = AArch64 ? 4 : 5;
    const std::string BeforeAnalysis =
        takeString(neverd_disasm_json(Session, Entry, 16));
    auto Before = llvm::json::parse(BeforeAnalysis);
    ASSERT_TRUE(static_cast<bool>(Before)) << BeforeAnalysis;
    ASSERT_NE(Before->getAsArray(), nullptr);
    EXPECT_EQ(Before->getAsArray()->size(), 4U);
    // A quick native decode must not start the full pipeline and publish the
    // entry. Function listing remains an inexpensive loader-only operation.
    EXPECT_EQ(neverd_func_count(Session), 0);

    std::array<std::string, 3> Disassemblies;
    for (size_t Order = 0; Order < Disassemblies.size(); ++Order) {
      SCOPED_TRACE(Order);
      ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
      if (Order == 2) {
        ASSERT_EQ(neverd_session_analyze(Session), 1)
            << takeString(neverd_last_error(Session));
      } else {
        ASSERT_FALSE(takeString(neverd_ir_low(Session, Entry)).empty())
            << takeString(neverd_last_error(Session));
        if (Order == 1)
          EXPECT_GT(neverd_func_count(Session), 0);
      }
      // Order 0 deliberately performs no synchronizing list/metadata query
      // between lazy IR production and disassembly.
      Disassemblies[Order] = takeString(neverd_disasm_json(Session, Entry, 16));
      auto Parsed = llvm::json::parse(Disassemblies[Order]);
      ASSERT_TRUE(static_cast<bool>(Parsed)) << Disassemblies[Order];
      const auto *Rows = Parsed->getAsArray();
      ASSERT_NE(Rows, nullptr);
      ASSERT_EQ(Rows->size(), 2U) << Disassemblies[Order];
      for (size_t I = 0; I < Rows->size(); ++I) {
        const auto *Row = (*Rows)[I].getAsObject();
        ASSERT_NE(Row, nullptr);
        const auto Address = Row->getString("addr");
        ASSERT_TRUE(Address);
        const uint64_t VA = std::stoull(Address->str(), nullptr, 16);
        EXPECT_EQ(VA, Entry + (I == 0 ? 0 : ReturnOffset));
        EXPECT_LT(VA, Entry + FunctionSize);
      }
      const int Index = neverd_func_find_by_addr(Session, Entry);
      ASSERT_GE(Index, 0);
      EXPECT_EQ(neverd_func_size(Session, Index), FunctionSize);
    }
    EXPECT_EQ(Disassemblies[0], Disassemblies[1]);
    EXPECT_EQ(Disassemblies[0], Disassemblies[2]);
  }
}

TEST_F(SessionCAPITest, NativeAnalysisPreservesLoaderNamesAndSavedRenames) {
  const std::string Path =
      write("named.elf", makeNamedNativeELF("named_entry"));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_EQ(neverd_func_count(Session), 1);
  const neverd_va_t Entry = neverd_func_entry(Session, 0);
  ASSERT_EQ(neverd_rename_func(Session, "named_entry", "reviewed_entry"), 0);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  EXPECT_EQ(neverd_func_count(Session), 1);
  EXPECT_EQ(neverd_func_entry(Session, 0), Entry);
  EXPECT_EQ(neverd_func_size(Session, 0), 6);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "reviewed_entry");
  ASSERT_TRUE(std::filesystem::remove(Path + ".neverd/renames.json"));
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "named_entry");
  EXPECT_EQ(neverd_func_count(Session), 1);
}

TEST_F(SessionCAPITest,
       NativeLLVMQueryUsesOriginalAddressForDebugNamedFunction) {
  const std::string Path = write("named.elf", makeNativeELF(false));
  const std::string Map =
      write("named.map", "VMA LMA Size Align Out In Symbol\n"
                         "00400078 00400078 00000006 1 .text\n"
                         "00400078 00400078 00000006 1 meaningful_name\n");
  neverd_session_set_map_path(Session, Map.c_str());
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const neverd_va_t Entry = neverd_session_entry_addr(Session);
  ASSERT_EQ(takeString(neverd_func_name(Session, 0)), "meaningful_name");

  const std::string LLVMIR = takeString(neverd_ir_llvm(Session, Entry));
  ASSERT_FALSE(LLVMIR.empty()) << takeString(neverd_last_error(Session));
  EXPECT_NE(LLVMIR.find("define "), std::string::npos) << LLVMIR;
  EXPECT_NE(LLVMIR.find("@meaningful_name("), std::string::npos) << LLVMIR;
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
  EXPECT_EQ(takeString(neverd_ir_llvm(Session, Entry)), LLVMIR);
}

TEST_F(SessionCAPITest, NativeLLVMQueryRejectsAnAddressThatOnlyMatchesAPrefix) {
  const std::string Path = write("anonymous.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const neverd_va_t Entry = neverd_session_entry_addr(Session);
  const std::string LLVMIR = takeString(neverd_ir_llvm(Session, Entry));
  ASSERT_FALSE(LLVMIR.empty()) << takeString(neverd_last_error(Session));

  EXPECT_TRUE(takeString(neverd_ir_llvm(Session, Entry >> 4)).empty());
  EXPECT_NE(takeString(neverd_last_error(Session)).find("not found"),
            std::string::npos);
  EXPECT_EQ(takeString(neverd_ir_llvm(Session, Entry)), LLVMIR);
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(SessionCAPITest, TargetOptionChangesInvalidatePreviouslyCachedLLVM) {
  const std::string Path = write("requires-shanghai.evm", "5f00");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_EQ(neverd_evm_set_hardfork(Session, "shanghai"), 1);
  const std::string LLVMIR = takeString(neverd_ir_llvm(Session, 0));
  ASSERT_FALSE(LLVMIR.empty()) << takeString(neverd_last_error(Session));

  ASSERT_EQ(neverd_evm_set_hardfork(Session, "london"), 1);
  EXPECT_TRUE(takeString(neverd_ir_llvm(Session, 0)).empty());
  EXPECT_NE(takeString(neverd_last_error(Session)).find("inactive opcode"),
            std::string::npos);

  ASSERT_EQ(neverd_evm_set_hardfork(Session, "shanghai"), 1);
  EXPECT_EQ(takeString(neverd_ir_llvm(Session, 0)), LLVMIR);
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
}

/// \p Text with each comment line's continuation joined to the line before,
/// so a sentence reads whole wherever the comment wraps it.
std::string unwrappedComments(std::string Text) {
  for (size_t At = Text.find("\n; "); At != std::string::npos;
       At = Text.find("\n; ", At))
    Text.replace(At, 3, " ");
  return Text;
}

llvm::json::Object takeView(const char *Text) {
  EXPECT_NE(Text, nullptr);
  const auto Owned = takeString(Text);
  auto Parsed = llvm::json::parse(Owned);
  EXPECT_TRUE(static_cast<bool>(Parsed)) << Owned;
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    return {};
  }
  auto *Object = Parsed->getAsObject();
  EXPECT_NE(Object, nullptr);
  return Object ? std::move(*Object) : llvm::json::Object{};
}

TEST_F(SessionCAPITest, RustAndGoPseudocodeDefineTheProgramsTypesAsTheyDo) {
  // A program that reads as Rust and as Go, whose PDB types a function's
  // parameter as a record of anonymous members: each view defines the
  // record as Local Types renders it in its language, and reaches the
  // member through what holds its anonymous union.
  const auto Fixtures =
      std::filesystem::path(__FILE__).parent_path() / "types" / "fixtures";
  std::ifstream Input(Fixtures / "rust_types.exe", std::ios::binary);
  const std::string Exe = write(
      "rust_types.exe", std::string(std::istreambuf_iterator<char>(Input), {}));
  neverd_session_set_pdb_path(Session,
                              (Fixtures / "rust_types.pdb").string().c_str());
  ASSERT_EQ(neverd_session_load(Session, Exe.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int Index = neverd_func_find_by_name(
      Session, "_RNvCs8vGhbR5OvgK_13rust_eh_probe4main");
  ASSERT_GE(Index, 0);
  const auto Entry = neverd_func_entry(Session, Index);
  const auto view = [&](const char *Stage, llvm::json::Object &First) {
    std::string Text;
    size_t Offset = 0;
    for (int Pages = 0; Pages < 64; ++Pages) {
      auto Page =
          takeView(neverd_ir_view_json(Session, Entry, Stage, Offset, 2048));
      if (!Offset)
        First = Page;
      if (!Page.getString("text"))
        break;
      Text += Page.getString("text")->str();
      const auto Next = Page.getInteger("next_offset");
      if (Page.getBoolean("complete").value_or(false) || !Next)
        break;
      Offset = static_cast<size_t>(*Next);
    }
    return Text;
  };
  const auto unread = [](const llvm::json::Object &Page) {
    const llvm::json::Array *Reasons = Page.getArray("unread");
    return Reasons ? Reasons->size() : size_t(0);
  };
  llvm::json::Object Page;
  const std::string Rust = view("rust", Page);
  EXPECT_NE(Rust.find("pub struct _DPC {\n    pub Anonymous: _DPC_0,"),
            std::string::npos)
      << Rust;
  EXPECT_NE(Rust.find("pub union _DPC_0 {"), std::string::npos);
  EXPECT_NE(Rust.find("(*Dpc).Anonymous.TargetInfoAsUlong"), std::string::npos);
  EXPECT_EQ(Rust.find("NEVERD_TYPE__DPC"), std::string::npos);
  EXPECT_EQ(unread(Page), 0u);
  // Go reads the union's members through its methods.
  const std::string Go = view("go", Page);
  EXPECT_NE(Go.find("func (s *_DPC_0) TargetInfoAsUlong() *uint32 {"),
            std::string::npos)
      << Go;
  EXPECT_NE(Go.find("*Dpc.Anonymous.TargetInfoAsUlong()"), std::string::npos);
  EXPECT_EQ(Go.find("NEVERD_TYPE__DPC"), std::string::npos);
  EXPECT_EQ(unread(Page), 0u);
  // C keeps the definitions as C defines them.
  const std::string C = view("c", Page);
  EXPECT_NE(C.find("#ifndef NEVERD_TYPE__DPC"), std::string::npos) << C;
  EXPECT_NE(C.find("Dpc->TargetInfoAsUlong"), std::string::npos);
}
TEST_F(SessionCAPITest,
       NativeIRViewPagesPreserveTextAndExactInstructionAnchors) {
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64 ? "AArch64 high VA" : "x86_64");
    const uint64_t Base = AArch64 ? 0xffff800000400000ULL : 0x400000;
    const std::string Path = write("mapped.elf", makeNativeELF(AArch64, Base));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
        << takeString(neverd_last_error(Session));
    const auto Entry = neverd_session_entry_addr(Session);
    const uint64_t ReturnAddress = Entry + (AArch64 ? 4 : 5);
    for (const char *Stage : {"low", "med", "high"}) {
      SCOPED_TRACE(Stage);
      const std::string Legacy = takeString(
          std::strcmp(Stage, "low") == 0   ? neverd_ir_low(Session, Entry)
          : std::strcmp(Stage, "med") == 0 ? neverd_ir_med(Session, Entry)
                                           : neverd_ir_high(Session, Entry));
      ASSERT_FALSE(Legacy.empty()) << takeString(neverd_last_error(Session));
      size_t Offset = 0, Anchors = 0;
      std::string Reassembled;
      std::set<std::string> ObjectIds;
      std::shared_ptr<const neverd::sdk::IRFunctionView> Kept;
      for (;;) {
        auto Page =
            takeView(neverd_ir_view_json(Session, Entry, Stage, Offset, 2));
        const auto &View = neverd::sdk::toSession(Session)->IRView;
        ASSERT_NE(View, nullptr);
        if (Kept)
          EXPECT_EQ(View, Kept);
        else
          Kept = View;
        ASSERT_EQ(Page.getString("mapping_status"), "instruction_anchors");
        EXPECT_EQ(Page.getBoolean("provenance_complete"), false);
        ASSERT_TRUE(Page.getString("text"));
        Reassembled += Page.getString("text")->str();
        const auto *Rows = Page.getArray("rows");
        ASSERT_NE(Rows, nullptr);
        ASSERT_LE(Rows->size(), 2U);
        for (size_t I = 0; I < Rows->size(); ++I) {
          const auto *Row = (*Rows)[I].getAsObject();
          ASSERT_NE(Row, nullptr);
          EXPECT_EQ(Row->getInteger("line"), Offset + I);
          ASSERT_TRUE(Row->getString("object_id"));
          EXPECT_TRUE(
              ObjectIds.insert(Row->getString("object_id")->str()).second);
          const auto *Addresses = Row->getArray("addresses");
          ASSERT_NE(Addresses, nullptr);
          if (Row->getString("mapping_status") == "instruction_anchor") {
            ASSERT_EQ(Addresses->size(), 1U);
            ASSERT_TRUE((*Addresses)[0].getAsString());
            const auto Address =
                std::stoull((*Addresses)[0].getAsString()->str(), nullptr, 16);
            EXPECT_TRUE(Address == Entry || Address == ReturnAddress);
            EXPECT_EQ(Row->getString("kind"), "operation");
            EXPECT_GE(Row->getInteger("origin_seq").value_or(-1), 0);
            ++Anchors;
          } else
            EXPECT_TRUE(Addresses->empty());
        }
        if (Page.getBoolean("complete").value_or(false)) {
          EXPECT_EQ(Page.getInteger("total_lines"), Offset + Rows->size());
          break;
        }
        ASSERT_TRUE(Page.getInteger("next_offset"));
        const auto Next = *Page.getInteger("next_offset");
        ASSERT_GT(Next, static_cast<int64_t>(Offset));
        Offset = static_cast<size_t>(Next);
        ASSERT_LT(Offset, 1000U);
      }
      EXPECT_GT(Anchors, 0U);
      EXPECT_EQ(Reassembled, Legacy);
      auto Beyond =
          takeView(neverd_ir_view_json(Session, Entry, Stage, 10000, 2));
      EXPECT_EQ(Beyond.getString("text"), "");
      EXPECT_TRUE(Beyond.getBoolean("complete").value_or(false));
      EXPECT_TRUE(Beyond.getArray("rows")->empty());
      auto First = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 2));
      EXPECT_EQ(neverd::sdk::toSession(Session)->IRView, Kept);
      EXPECT_TRUE(llvm::StringRef(Reassembled)
                      .starts_with(First.getString("text").value_or("")));
      neverd::sdk::SessionTestAccess::clearPipeline(
          *neverd::sdk::toSession(Session));
      EXPECT_EQ(neverd::sdk::toSession(Session)->IRView, nullptr);
      auto Rebuilt = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 2));
      EXPECT_NE(neverd::sdk::toSession(Session)->IRView, Kept);
      EXPECT_EQ(Rebuilt.getString("text"), First.getString("text"));
    }
  }
}

TEST_F(SessionCAPITest, ImageViewKeepsUnknownStorageOutOfStandaloneC) {
  // lea rax, [rip + data]; ret. No symbol bounds the writable object.
  std::string Code("\x48\x8d\x05", 3);
  const uint32_t Delta = DataELFData - (DataELFEntry + 7);
  for (unsigned I = 0; I < 4; ++I)
    Code += static_cast<char>(Delta >> (8 * I));
  Code += '\xc3';
  // Its bytes run past any initializer C is given (zeros would need none).
  const auto Path =
      write("image-view.elf",
            makeDataELF(
                std::string(neverd::limits::kMaxSingleGlobalEmbedLen + 1, 'Z'),
                Code, /*Writable=*/true));
  for (bool ViewFirst : {false, true}) {
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    ASSERT_EQ(neverd_rename_addr(Session, DataELFData, "large_object"), 0);
    const auto CheckStandalone = [&] {
      EXPECT_TRUE(takeString(neverd_decompile(Session, DataELFEntry)).empty());
      EXPECT_NE(takeString(neverd_last_error(Session)).find("storage extent"),
                std::string::npos);
    };
    if (!ViewFirst)
      CheckStandalone();
    const auto View =
        takeString(neverd_decompile_image_view(Session, DataELFEntry));
    ASSERT_NE(View.find("#define large_object"), std::string::npos) << View;
    auto Page =
        takeView(neverd_ir_view_json(Session, DataELFEntry, "c", 0, 2048));
    EXPECT_EQ(Page.getString("text"), View);
    CheckStandalone();
    EXPECT_EQ(takeString(neverd_decompile_image_view(Session, DataELFEntry)),
              View);
  }
}

TEST_F(SessionCAPITest, AssemblyViewPagesPhysicalInstructionsOnly) {
  // mov eax,edi; jmp over two bytes; add eax,7; ret. The source expression
  // folds away both the copy and the jump. Neither may disappear from ASM.
  const std::string Code("\x89\xf8\xeb\x02\x90\x90\x83\xc0\x07\xc3", 10);
  const auto Path = write("asm.elf", makeNativeELF(false, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Before = takeString(neverd_decompile_image_view(Session, Entry));
  ASSERT_NE(Before.find("return "), std::string::npos) << Before;
  std::string Text;
  std::vector<uint64_t> Addresses;
  for (size_t Offset = 0;;) {
    auto Page = takeView(neverd_ir_view_json(Session, Entry, "asm", Offset, 2));
    ASSERT_TRUE(Page.getString("text"))
        << takeString(neverd_last_error(Session));
    EXPECT_EQ(Page.getString("dialect"), "c");
    EXPECT_FALSE(Page.get("source_variables"));
    EXPECT_EQ(Page.getBoolean("provenance_complete"), false);
    Text += Page.getString("text")->str();
    for (const auto &Row : *Page.getArray("rows")) {
      const auto &R = *Row.getAsObject();
      EXPECT_FALSE(R.get("origin_seq"));
      if (R.getString("kind") == "label") {
        EXPECT_EQ(R.getString("label"), "loc_40007E");
        EXPECT_EQ(R.getString("label_address"), "0x40007E");
        EXPECT_TRUE(R.getArray("addresses")->empty());
      }
      for (const auto &VA : *R.getArray("addresses"))
        Addresses.push_back(std::stoull(VA.getAsString()->str(), nullptr, 16));
    }
    if (Page.getBoolean("complete").value_or(false))
      break;
    ASSERT_GT(Page.getInteger("next_offset").value_or(0), Offset);
    Offset = *Page.getInteger("next_offset");
  }
  EXPECT_EQ(Addresses,
            (std::vector<uint64_t>{Entry, Entry + 2, Entry + 6, Entry + 9}));
  EXPECT_NE(Text.find("__asm {\n        mov eax, edi\n        jmp "),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("jmp loc_40007E\n    loc_40007E:\n        add "),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("add eax, 7\n        ret\n    }"), std::string::npos);
  EXPECT_EQ(Text.find("return "), std::string::npos);
  EXPECT_EQ(Text.find("nop"), std::string::npos);
  llvm::StringRef Header = llvm::StringRef(Text).split('\n').first;
  ASSERT_TRUE(Header.consume_front("__declspec(naked) ")) << Text;
  EXPECT_NE(Before.find(Header.str()), std::string::npos);
  EXPECT_EQ(Before.find("naked"), std::string::npos);
  auto ATT = takeView(neverd_ir_view_json(Session, Entry, "asm-att", 0, 100));
  ASSERT_TRUE(ATT.getString("text"));
  EXPECT_TRUE(ATT.getString("text")->contains("movl %edi, %eax"));
  EXPECT_TRUE(ATT.getString("text")->starts_with("__attribute__((naked)) "));
  EXPECT_TRUE(ATT.getString("text")->contains("jmp .Lloc_40007E"));
  EXPECT_TRUE(ATT.getString("text")->contains("\".Lloc_40007E:\\n\\t\""));
  EXPECT_TRUE(ATT.getString("text")->contains("__asm__ volatile("));
  EXPECT_EQ(takeString(neverd_decompile_image_view(Session, Entry)), Before);
}

TEST_F(SessionCAPITest, AssemblyLabelsUseVerifiedLocalInstructionStarts) {
  // Two jumps share an exit. The first page must already know its name.
  auto Read = [&](llvm::StringRef Name, llvm::StringRef Body,
                  bool ARM = false) {
    const auto Path = write(Name.str(), makeNativeELF(ARM, 0x400000, {}, Body));
    EXPECT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    return takeView(neverd_ir_view_json(
        Session, neverd_session_entry_addr(Session), "asm", 0, 100));
  };
  auto Shared =
      Read("shared.elf", "\x85\xff\x74\x06\x85\xf6\x74\x02\x89\xf0\xc3");
  ASSERT_TRUE(Shared.getString("text"));
  const auto SharedText = *Shared.getString("text");
  EXPECT_EQ(SharedText.count("je loc_400082\n"), 2u) << SharedText.str();
  EXPECT_EQ(SharedText.count("loc_400082:\n"), 1u);
  ASSERT_TRUE(Shared.getArray("rows"));
  unsigned Links = 0;
  for (const auto &Row : *Shared.getArray("rows")) {
    const auto &R = *Row.getAsObject();
    if (R.getString("label") != "loc_400082")
      continue;
    ++Links;
    EXPECT_EQ(R.getString("label_address"), "0x400082");
    EXPECT_EQ(R.getArray("addresses")->size(),
              R.getString("kind") == "label" ? 0u : 1u);
  }
  EXPECT_EQ(Links, 3u);
  // The loop reaches the very first instruction. A call to a separate
  // routine and a RIP-relative import slot are not local branches.
  auto Loop = Read("loop.elf", "\x85\xff\x75\xfc\xc3");
  ASSERT_TRUE(Loop.getString("text"));
  EXPECT_TRUE(Loop.getString("text")->contains("loc_400078:\n        test "));
  EXPECT_TRUE(Loop.getString("text")->contains("jne loc_400078"));
  auto Outside = Read("outside.elf", "\x85\xff\x74\x1f\xc3");
  ASSERT_TRUE(Outside.getString("text"));
  EXPECT_TRUE(Outside.getString("text")->contains("je 0x40009b"));
  EXPECT_FALSE(Outside.getString("text")->contains("loc_"));
  auto Failed = Read("failed.elf", "\x85\xff\x74\x01\xc3\x0f\x0c");
  ASSERT_TRUE(Failed.getString("text"));
  EXPECT_TRUE(Failed.getString("text")->contains("je 0x40007d"));
  EXPECT_TRUE(Failed.getString("text")->contains(".byte 0x0f"));
  EXPECT_FALSE(Failed.getString("text")->contains("loc_"));
  auto Call = Read("call.elf",
                   llvm::StringRef("\xe8\x01\0\0\0\xc3\xb8\x09\0\0\0\xc3", 12));
  ASSERT_TRUE(Call.getString("text"));
  EXPECT_FALSE(Call.getString("text")->contains("loc_"));
  auto Slot =
      Read("slot.elf", llvm::StringRef("\x48\x83\xec\x08\xff\x15\xdb\x11\0\0"
                                       "\x48\x83\xc4\x08\xc3",
                                       15));
  ASSERT_TRUE(Slot.getString("text"));
  EXPECT_TRUE(
      Slot.getString("text")->contains("call qword ptr [rip + 0x11db]"));
  EXPECT_FALSE(Slot.getString("text")->contains("loc_"));
  // TBZ has two immediate operands. Only the final one is the branch target.
  auto ARM =
      Read("tbz.elf",
           llvm::StringRef("\x40\0\x18\x36\xe0\0\x80\x52\xc0\x03\x5f\xd6", 12),
           true);
  ASSERT_TRUE(ARM.getString("text"));
  EXPECT_TRUE(ARM.getString("text")->contains("tbz w0, #3, .Lloc_400080"))
      << ARM.getString("text")->str();
  EXPECT_TRUE(ARM.getString("text")->contains("\".Lloc_400080:\\n\\t\""));
}

TEST_F(SessionCAPITest, AssemblyCommentsUseOnlyResolvedReferences) {
  // mov eax,[counter]; call helper; call [import]; ret. The helper is
  // deliberately beyond the listing, and the import is a data slot.
  std::string Code("\x8b\x05\x4a\x0f\0\0\xe8\x0d\0\0\0"
                   "\xff\x15\x47\x0f\0\0\xc3",
                   18);
  Code.resize(24, '\x90');
  Code += "\x31\xc0\xc3";
  const auto Path =
      write("asm-refs.elf", makeDataELF(std::string(16, '\0'), Code, true));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  State.Img.Symbols = {{"caller", DataELFEntry, 18, true},
                       {"helper", DataELFEntry + 24, 3, true},
                       {"counter", DataELFData, 4}};
  State.Img.Imports.push_back({"test", "report", 0, DataELFData + 8});
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  for (const char *Stage : {"asm", "asm-att"}) {
    auto Page =
        takeView(neverd_ir_view_json(Session, DataELFEntry, Stage, 0, 100));
    ASSERT_TRUE(Page.getString("text"))
        << takeString(neverd_last_error(Session));
    const auto Text = *Page.getString("text");
    EXPECT_TRUE(Text.contains("  // data: counter\n")) << Text.str();
    EXPECT_TRUE(Text.contains("0x4000c8")) << Text.str();
    EXPECT_TRUE(Text.contains("  // call: helper\n")) << Text.str();
    EXPECT_TRUE(Text.contains("  // import: report\n")) << Text.str();
    EXPECT_FALSE(Text.contains("loc_"));
  }
  ASSERT_EQ(neverd_rename_addr(Session, DataELFData, "total"), 0);
  ASSERT_EQ(neverd_rename_addr(Session, DataELFEntry + 24, "assist"), 0);
  auto Page =
      takeView(neverd_ir_view_json(Session, DataELFEntry, "asm-att", 0, 100));
  ASSERT_TRUE(Page.getString("text"));
  const auto Text = *Page.getString("text");
  EXPECT_TRUE(Text.contains("// data: total\n")) << Text.str();
  EXPECT_TRUE(Text.contains("// call: assist\n")) << Text.str();
}

TEST_F(SessionCAPITest, AssemblyCommentsCannotAddRowsOrGuessACallee) {
  // The displacement is a real data reference, but not a usable comment.
  // CALL RAX does not prove the callee, even after loading an address.
  const std::string Code("\x48\x8b\x05\x49\x0f\0\0\xff\xd0\xc3", 10);
  const auto Path =
      write("asm-unsafe-name.elf", makeDataELF(std::string(8, '\0'), Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  State.Img.Symbols = {{"runtime.gopanic", DataELFEntry, Code.size(), true},
                       {"bad*/\nextra", DataELFData, 8}};
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  auto Page =
      takeView(neverd_ir_view_json(Session, DataELFEntry, "asm", 0, 100));
  ASSERT_TRUE(Page.getString("text"));
  const auto Text = *Page.getString("text");
  EXPECT_TRUE(Text.contains("call rax\n")) << Text.str();
  EXPECT_FALSE(Text.contains("extra"));
  EXPECT_FALSE(Text.contains("// call:"));
}

TEST_F(SessionCAPITest, AssemblyGoSyntaxIsChosenForTheWholeFunction) {
  // A supported MOV followed by an unsupported memory operand. The first
  // instruction's spelling must not depend on which page the caller reads.
  const auto Path =
      write("go-mixed.elf",
            makeNamedNativeELF("runtime.gopanic", 0x400000, false,
                               "\x48\x89\xf8\x48\x8b\x0f\x48\x01\xc8\xc3"));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  for (const char *Stage : {"asm", "asm-att"}) {
    const bool ATT = llvm::StringRef(Stage).ends_with("-att");
    auto First = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 3));
    auto All = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 100));
    ASSERT_TRUE(First.getString("text"));
    ASSERT_TRUE(All.getString("text"));
    const auto Text = *All.getString("text");
    EXPECT_TRUE(Text.starts_with(*First.getString("text")));
    EXPECT_TRUE(First.getString("text")->contains(ATT ? "movq %rdi, %rax"
                                                      : "mov rax, rdi"));
    EXPECT_TRUE(
        Text.contains(ATT ? "movq (%rdi), %rcx" : "mov rcx, qword ptr [rdi]"))
        << Text.str();
    EXPECT_FALSE(Text.contains("MOVQ"));
    EXPECT_FALSE(Text.contains("ADDQ"));
    EXPECT_FALSE(Text.contains("RET"));
  }
}

TEST_F(SessionCAPITest, AssemblyLabelsFollowTheFunctionsLanguage) {
  for (const auto &[Name, Language] : std::vector<std::array<std::string, 2>>{
           {"_ZN4Demo4workEi", "cpp"},
           {"_RNvCs8vGhbR5OvgK_13rust_eh_probe4main", "rust"},
           {"runtime.gopanic", "go"}}) {
    SCOPED_TRACE(Name);
    // test edi,edi; je ret; nop; ret
    const auto Path = write(
        Language + "-labels.elf",
        makeNamedNativeELF(Name, 0x400000, false, "\x85\xff\x74\x01\x90\xc3"));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const auto Entry = neverd_session_entry_addr(Session);
    for (const char *Stage : {"asm", "asm-att", "asm-c", "asm-c-att"}) {
      SCOPED_TRACE(Stage);
      auto Page = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 100));
      ASSERT_TRUE(Page.getString("text"));
      const auto Text = *Page.getString("text");
      const bool ForceC = llvm::StringRef(Stage).starts_with("asm-c");
      if (!ForceC && Language == "rust") {
        EXPECT_TRUE(Text.contains("\"je 2f\",  // loc_40007D")) << Text.str();
        EXPECT_TRUE(Text.contains("\"2:\",  // loc_40007D"));
        EXPECT_FALSE(Text.contains("\"loc_"));
      } else if (!ForceC && Language == "go") {
        EXPECT_TRUE(Text.contains(llvm::StringRef(Stage).ends_with("-att")
                                      ? "/* Go asm (naked; native AT&T)"
                                      : "/* Go asm (naked; native Intel)"));
        EXPECT_TRUE(Text.contains("je loc_40007D"));
        EXPECT_TRUE(Text.contains("loc_40007D:\n        ret"));
      } else {
        const char *Label = llvm::StringRef(Stage).ends_with("-att")
                                ? ".Lloc_40007D"
                                : "loc_40007D";
        EXPECT_TRUE(Text.contains(std::string("je ") + Label)) << Text.str();
        EXPECT_TRUE(Text.contains(std::string(Label) + ":"));
      }
    }
  }
}

TEST_F(SessionCAPITest, AssemblyRustLabelsHaveDirectionsAndSkipBinaryLiterals) {
  // The last forward target is itself a self-branch. It gets one
  // definition, and the ninth numeric label must be 12, not 10 or 11.
  std::string Body;
  for (int I = 0; I < 9; ++I)
    Body += "\x85\xff\x74\x01\x90";
  Body += "\x75\xfe\xc3";
  const auto Path =
      write("rust-loop.elf",
            makeNamedNativeELF("_RNvCs8vGhbR5OvgK_13rust_eh_probe4main",
                               0x400000, false, Body));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto Page = takeView(neverd_ir_view_json(
      Session, neverd_session_entry_addr(Session), "asm", 0, 100));
  ASSERT_TRUE(Page.getString("text"));
  const auto Text = *Page.getString("text");
  EXPECT_TRUE(Text.contains("\"je 12f\",  // loc_4000A5")) << Text.str();
  EXPECT_TRUE(Text.contains("\"jne 12b\",  // loc_4000A5"));
  EXPECT_EQ(Text.count("\"12:\",  // loc_4000A5"), 1u);
}

TEST_F(SessionCAPITest, AssemblyViewUsesTheFunctionsLanguage) {
  for (const auto &[Name, Language, Header, Block] :
       std::vector<std::array<std::string, 4>>{
           {"_ZN4Demo4workEi", "cpp", "Demo::work(", "__asm {"},
           {"_RNvCs8vGhbR5OvgK_13rust_eh_probe4main", "rust",
            "fn rust_eh_probe::main(", "core::arch::naked_asm!("},
           {"runtime.gopanic", "go", "func ", "/* Go asm (naked)"}}) {
    SCOPED_TRACE(Name);
    const auto Path = write(Language + ".elf", makeNamedNativeELF(Name));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const auto Entry = neverd_session_entry_addr(Session);
    auto Page = takeView(neverd_ir_view_json(Session, Entry, "asm", 0, 100));
    ASSERT_TRUE(Page.getString("text"))
        << takeString(neverd_last_error(Session));
    const auto Text = *Page.getString("text");
    EXPECT_EQ(Page.getString("dialect"), Language);
    EXPECT_TRUE(Text.contains(Header)) << Text.str();
    EXPECT_TRUE(Text.contains(Block)) << Text.str();
    EXPECT_FALSE(Text.contains("return "));
    if (Language == "go") {
      EXPECT_TRUE(Text.contains("MOVL $7, AX")) << Text.str();
      EXPECT_TRUE(Text.contains("RET\n    */")) << Text.str();
    }
    if (Language == "rust") {
      EXPECT_TRUE(Text.starts_with("#[unsafe(naked)]\n"));
      EXPECT_FALSE(Text.contains("unsafe {"));
      EXPECT_TRUE(Text.contains("\"ret\",")) << Text.str();
      auto ATT =
          takeView(neverd_ir_view_json(Session, Entry, "asm-att", 0, 100));
      ASSERT_TRUE(ATT.getString("text"));
      EXPECT_TRUE(ATT.getString("text")->contains("options(raw, att_syntax)"));
    }
    auto C = takeView(neverd_ir_view_json(Session, Entry, "asm-c", 0, 100));
    EXPECT_EQ(C.getString("dialect"), "c");
    EXPECT_TRUE(C.getString("text")->starts_with("__declspec(naked) "));
    EXPECT_TRUE(C.getString("text").value_or("").contains("__asm {"));
  }
  const auto Path = write("asm-arm.elf", makeNativeELF(true));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto ARM = takeView(neverd_ir_view_json(
      Session, neverd_session_entry_addr(Session), "asm", 0, 100));
  ASSERT_TRUE(ARM.getString("text"));
  EXPECT_TRUE(ARM.getString("text")->contains("mov w0, #7"));
  EXPECT_TRUE(ARM.getString("text")->contains("\"ret"));
}

TEST_F(SessionCAPITest, PartialSourceKeepsBothSidesOfAnUnliftedInstruction) {
  // mov eax,esi; xacquire lock xadd [rdi],eax; mov eax,42; ret.
  constexpr char Code[] = "\x89\xf0\xf2\xf0\x0f\xc1\x07\xb8\x2a\0\0\0\xc3";
  const auto Path =
      write("partial.elf",
            makeNativeELF(false, 0x400000, {}, {Code, sizeof(Code) - 1}));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto View = takeString(neverd_decompile_image_view(Session, Entry));
  ASSERT_FALSE(View.empty()) << takeString(neverd_last_error(Session));
  const auto Asm = View.find("__asm { xacquire lock xadd");
  ASSERT_NE(Asm, std::string::npos) << View;
  EXPECT_LT(View.find("mov eax, esi"), Asm);
  EXPECT_NE(
      View.find("unsupported instruction at " + neverd::sdk::vaHex(Entry + 2)),
      std::string::npos);
  EXPECT_NE(View.find("mov eax, 0x2a", Asm), std::string::npos);
  EXPECT_NE(View.find("return;", Asm), std::string::npos);
  EXPECT_EQ(View.find("__asm", Asm + 1), std::string::npos);
  auto Assembly = takeView(neverd_ir_view_json(Session, Entry, "asm", 0, 100));
  ASSERT_TRUE(Assembly.getString("text"));
  EXPECT_EQ(Assembly.getBoolean("partial"), true);
  EXPECT_TRUE(Assembly.getString("text")->contains("mov eax, esi"));
  EXPECT_TRUE(Assembly.getString("text")->contains("xacquire lock xadd"));
  EXPECT_TRUE(Assembly.getString("text")->contains("effects unknown"));
  EXPECT_TRUE(Assembly.getString("text")->contains("mov eax, 0x2a"));
  EXPECT_FALSE(Assembly.getString("text")->contains("return;"));
  EXPECT_FALSE(Assembly.getString("text")->contains("INT_ZEXT"));
  for (const char *Stage : {"c", "llvmc", "source"}) {
    SCOPED_TRACE(Stage);
    std::vector<uint64_t> Addresses;
    std::string Text;
    size_t Offset = 0;
    for (;;) {
      auto Page =
          takeView(neverd_ir_view_json(Session, Entry, Stage, Offset, 2));
      ASSERT_EQ(Page.getBoolean("partial"), true);
      ASSERT_TRUE(Page.getString("text"));
      Text += Page.getString("text")->str();
      ASSERT_NE(Page.getArray("rows"), nullptr);
      for (const auto &R : *Page.getArray("rows")) {
        const auto *Sites = R.getAsObject()->getArray("addresses");
        ASSERT_NE(Sites, nullptr);
        if (!Sites->empty() &&
            Sites->front().getAsString() == neverd::sdk::vaHex(Entry + 2)) {
          const auto *Asm = R.getAsObject()->getObject("x86_asm");
          ASSERT_NE(Asm, nullptr);
          EXPECT_EQ(Asm->getString("source"), Asm->getString("intel"));
          EXPECT_TRUE(Asm->getString("intel").value_or("").contains(
              "xadd dword ptr [rdi], eax"));
          EXPECT_TRUE(Asm->getString("att").value_or("").contains(
              "xaddl %eax, (%rdi)"));
          EXPECT_TRUE(
              Asm->getString("att").value_or("").contains("xacquire lock"));
        }
        for (const auto &Site : *Sites)
          Addresses.push_back(
              std::stoull(Site.getAsString()->str(), nullptr, 16));
      }
      if (Page.getBoolean("complete").value_or(false))
        break;
      ASSERT_GT(Page.getInteger("next_offset").value_or(0), Offset);
      Offset = *Page.getInteger("next_offset");
    }
    EXPECT_EQ(Text, View);
    EXPECT_EQ(Addresses,
              (std::vector<uint64_t>{Entry, Entry + 2, Entry + 7, Entry + 12}));
  }
  // Inspection must not populate the ordinary C, IR or LLVM caches.
  EXPECT_TRUE(takeString(neverd_decompile(Session, Entry)).empty());
  EXPECT_NE(takeString(neverd_last_error(Session)).find("rejected-incomplete"),
            std::string::npos);
  EXPECT_TRUE(takeString(neverd_decompile_llvm(Session, Entry)).empty());
  EXPECT_NE(takeString(neverd_last_error(Session)).find("rejected-incomplete"),
            std::string::npos);
  for (const char *Stage : {"low", "med", "high", "llvm"}) {
    EXPECT_EQ(neverd_ir_view_json(Session, Entry, Stage, 0, 10), nullptr);
    EXPECT_FALSE(takeString(neverd_last_error(Session)).empty());
  }
}

TEST_F(SessionCAPITest, X86AsmDisplayDoesNotChangeSourceOrDisassembly) {
  // xor eax,eax; mov ax,ds; ret. The source contains a GNU asm operand
  // template; its reading aid must come from the original instruction.
  constexpr char Code[] = "\x31\xc0\x66\x8c\xd8\xc3";
  const auto Path =
      write("selector.elf",
            makeNativeELF(false, 0x400000, {}, {Code, sizeof(Code) - 1}));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Before = takeString(neverd_disasm_json(Session, Entry, 3));
  for (const char *Stage : {"c", "llvmc", "source"}) {
    SCOPED_TRACE(Stage);
    auto Page = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 100));
    ASSERT_TRUE(Page.getString("text"));
    EXPECT_TRUE(Page.getString("text")->contains("mov %%ds, %0"));
    ASSERT_NE(Page.getArray("rows"), nullptr);
    unsigned Count = 0;
    for (const auto &Row : *Page.getArray("rows"))
      if (const auto *Asm = Row.getAsObject()->getObject("x86_asm")) {
        ++Count;
        EXPECT_TRUE(
            Asm->getString("intel").value_or("").contains("mov ax, ds"));
        EXPECT_TRUE(Asm->getString("att").value_or("").contains("%ds, %ax"));
        ASSERT_TRUE(Asm->getString("source"));
        EXPECT_TRUE(
            Page.getString("text")->contains(*Asm->getString("source")));
      }
    EXPECT_EQ(Count, 1u);
  }
  EXPECT_EQ(Before, takeString(neverd_disasm_json(Session, Entry, 3)));
}

TEST_F(SessionCAPITest, ScalarX86DisplayKeepsTheValueAndReadsTheInstruction) {
  // mov edx,edi; in al,dx; test al,al; setne al; movzx eax,al; ret.
  // A consumer of the byte can also be an origin of the printed line.
  constexpr char Code[] = "\x89\xfa\xec\x84\xc0\x0f\x95\xc0\x0f\xb6\xc0\xc3";
  const auto Path =
      write("scalar.elf",
            makeNativeELF(false, 0x400000, {}, {Code, sizeof(Code) - 1}));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  for (const char *Stage : {"c", "llvmc"}) {
    SCOPED_TRACE(Stage);
    auto Page = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 100));
    ASSERT_TRUE(Page.getString("text"));
    const auto Text = *Page.getString("text");
    EXPECT_TRUE(Text.contains(" = __inbyte(")) << Text.str();
    EXPECT_FALSE(Text.contains(" = NEVERD_X86_SCALAR_SYSTEM(")) << Text.str();
    ASSERT_NE(Page.getArray("rows"), nullptr);
    unsigned Count = 0;
    for (const auto &Row : *Page.getArray("rows"))
      if (const auto *Asm = Row.getAsObject()->getObject("x86_asm")) {
        ++Count;
        EXPECT_TRUE(Asm->getString("intel").value_or("").contains("in al, dx"));
        EXPECT_TRUE(Asm->getString("att").value_or("").contains("%dx, %al"));
        ASSERT_TRUE(Asm->getString("source"));
        EXPECT_TRUE(Text.contains(*Asm->getString("source")));
      }
    EXPECT_EQ(Count, 1u) << Text.str();

    // Keep the real instruction origin while varying only the spelling of
    // the argument. A bit cast can enclose a second effect or another cast.
    auto &State = *neverd::sdk::toSession(Session);
    using Route = neverd::sdk::Session::SourceRoute;
    const auto Kind =
        std::strcmp(Stage, "c") == 0 ? Route::ImageViewC : Route::LLVMC;
    const auto *Kept = State.findFunctionSource(Entry, Kind);
    ASSERT_NE(Kept, nullptr);
    ASSERT_TRUE(Kept->Map);
    neverd::CSourceAnchor Read;
    Read.Function = Entry;
    for (const auto &Anchor : Kept->Map->Anchors)
      for (const auto &Origin : Anchor.Occurrences)
        if (Origin.Address == Entry + 2)
          Read.Occurrences.push_back(Origin);
    ASSERT_FALSE(Read.Occurrences.empty());
    for (const auto &[Argument, Expected] :
         {std::pair{"__builtin_bit_cast(int16_t, (uint16_t)port)", true},
          std::pair{
              "__builtin_bit_cast(int16_t, __builtin_bit_cast(uint16_t, port))",
              true},
          std::pair{"__builtin_bit_cast(int16_t, __inword(port))", false},
          std::pair{"f__builtin_bit_cast(int16_t, port)", false},
          std::pair{"__builtin_bit_cast_other(port)", false}}) {
      SCOPED_TRACE(Argument);
      const std::string Call = std::string("__inbyte(") + Argument + ");";
      const std::string Line = "v = " + Call;
      neverd::CSourceMap Map;
      Read.Span = {0, Line.size()};
      Map.Anchors = {Read};
      State.rememberFunctionSource(Entry, Kind, Line, &Map);
      const auto View =
          takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 1));
      EXPECT_EQ(View.getString("text"), Line);
      const auto *Rows = View.getArray("rows");
      ASSERT_NE(Rows, nullptr);
      ASSERT_EQ(Rows->size(), 1u);
      const auto *Row = Rows->front().getAsObject();
      ASSERT_NE(Row, nullptr);
      EXPECT_EQ(Row->getString("mapping_status"), "instruction_anchor");
      const auto *Asm = Row->getObject("x86_asm");
      EXPECT_EQ(Asm != nullptr, Expected);
      if (Asm)
        EXPECT_EQ(Asm->getString("source"), Call);
    }
  }
}

TEST_F(SessionCAPITest, PartialSourceMarksEachRefusalStartingAtTheEntry) {
  // The CFG stops at the first XADD. The listing can still identify the
  // second one without treating either as a no-op or losing the final RET.
  const std::string Xadd = "\xf2\xf0\x0f\xc1\x07";
  const auto Path =
      write("multiple.elf", makeNativeELF(false, 0x400000, {},
                                          Xadd + "\x89\xf0" + Xadd + "\xc3"));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  auto Page = takeView(neverd_ir_view_json(Session, Entry, "llvmc", 0, 20));
  ASSERT_TRUE(Page.getString("text")) << takeString(neverd_last_error(Session));
  const auto Text = *Page.getString("text");
  EXPECT_EQ(Text.count("__asm { xacquire lock xadd"), 2u) << Text.str();
  EXPECT_EQ(Text.count("unsupported instruction at"), 2u);
  EXPECT_TRUE(Text.contains("mov eax, esi"));
  EXPECT_TRUE(Text.contains("return;"));
  EXPECT_EQ(takeString(neverd_decompile_image_view(Session, Entry)),
            Text.str());
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());

  const auto Clean = write("reloaded.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Clean.c_str()), 1);
  auto Full = takeView(neverd_ir_view_json(Session, Entry, "c", 0, 20));
  EXPECT_FALSE(Full.getBoolean("partial").value_or(false));
  ASSERT_TRUE(Full.getString("text"));
  EXPECT_TRUE(Full.getString("text")->contains("return 7;"));
}

TEST_F(SessionCAPITest, PartialSourceResumesOnlyAtKnownInstructionBoundaries) {
  // test ecx,ecx; je good; undecodable 0f 0c; good: mov eax,42; ret.
  // The same tail without the incoming edge is not a resynchronization point.
  for (bool Branch : {false, true}) {
    constexpr char Tail[] = "\x0f\x0c\xb8\x2a\0\0\0\xc3";
    std::string Code = Branch ? "\x85\xc9\x74\x02" : "\x89\xf0";
    Code.append(Tail, sizeof(Tail) - 1);
    const auto Path =
        write("decode-gap.elf", makeNativeELF(false, 0x400000, {}, Code));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const auto Entry = neverd_session_entry_addr(Session);
    const auto Text = takeString(neverd_decompile_image_view(Session, Entry));
    ASSERT_FALSE(Text.empty()) << takeString(neverd_last_error(Session));
    EXPECT_NE(Text.find("decode failure at"), std::string::npos) << Text;
    EXPECT_NE(Text.find("__asm { .byte 0x0f }"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("mov eax, 0x2a") != std::string::npos, Branch) << Text;
    EXPECT_EQ(Text.find("return;") != std::string::npos, Branch) << Text;
    auto Page = takeView(neverd_ir_view_json(Session, Entry, "asm", 0, 100));
    ASSERT_TRUE(Page.getString("text"));
    const auto Listing = *Page.getString("text");
    EXPECT_TRUE(Listing.contains(".byte 0x0f")) << Listing.str();
    EXPECT_TRUE(Listing.contains("decode failure at"));
    EXPECT_EQ(Listing.contains("mov eax, 0x2a"), Branch) << Listing.str();
    EXPECT_EQ(Listing.contains("je loc_40007E"), Branch) << Listing.str();
    EXPECT_EQ(Listing.contains("loc_40007E:\n        mov eax, 0x2a"), Branch);
    EXPECT_FALSE(Listing.contains("loc_40007C:"));
  }
}

TEST_F(SessionCAPITest, CSourcePagesRetainCanonicalReturnAnchors) {
  for (bool AArch64 : {false, true}) {
    const uint64_t Base = AArch64 ? 0xffff800000400000ULL : 0x400000;
    const auto Path = write("source-anchors.elf", makeNativeELF(AArch64, Base));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const auto Entry = neverd_session_entry_addr(Session);
    const auto Return = Entry + (AArch64 ? 4 : 5);
    for (const char *Stage : {"c", "llvmc", "source"}) {
      SCOPED_TRACE(Stage);
      const auto Original =
          takeString(std::strcmp(Stage, "llvmc") == 0
                         ? neverd_decompile_llvm(Session, Entry)
                         : neverd_decompile_image_view(Session, Entry));
      ASSERT_FALSE(Original.empty());
      std::string Text;
      size_t Offset = 0, Mapped = 0;
      for (;;) {
        auto Page =
            takeView(neverd_ir_view_json(Session, Entry, Stage, Offset, 2));
        ASSERT_EQ(Page.getString("mapping_status"), "instruction_anchors");
        EXPECT_EQ(Page.getInteger("byte_offset"), Text.size());
        const auto Chunk = Page.getString("text");
        ASSERT_TRUE(Chunk);
        Text += Chunk->str();
        const auto *Rows = Page.getArray("rows");
        ASSERT_NE(Rows, nullptr);
        for (const auto &Value : *Rows) {
          const auto *Row = Value.getAsObject();
          ASSERT_NE(Row, nullptr);
          const auto *Addresses = Row->getArray("addresses");
          ASSERT_NE(Addresses, nullptr);
          if (!Addresses->empty()) {
            ASSERT_EQ(Addresses->size(), 1u);
            const auto Address = Addresses->front().getAsString();
            ASSERT_TRUE(Address);
            EXPECT_EQ(std::stoull(Address->str(), nullptr, 16), Return);
            EXPECT_EQ(Row->getString("mapping_status"), "instruction_anchor");
            ++Mapped;
          }
        }
        if (Page.getBoolean("complete").value_or(false))
          break;
        ASSERT_TRUE(Page.getInteger("next_offset"));
        Offset = *Page.getInteger("next_offset");
        ASSERT_LT(Offset, 1000u);
      }
      EXPECT_EQ(Text, Original);
      EXPECT_GT(Mapped, 0u);
    }
  }
}

TEST_F(SessionCAPITest, SourcePagesKeepEscapedTextAndMetadata) {
  const auto Input = write("page-join.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  auto &State = *neverd::sdk::toSession(Session);
  using Route = neverd::sdk::Session::SourceRoute;
  const std::string First = "/* \"{a,b}\" */\n";
  const std::string Last = R"(return "x\\y";)";
  neverd::CSourceMap Map;
  Map.VariableSnapshot = "a\"b\\c\n{}";
  using Name = neverd::CSourceName;
  Map.Names = {{Name::Kind::Function, "visit", "a\"b\\c\n", Entry},
               {Name::Kind::Object, "item", "item", Entry + 1},
               {Name::Kind::Function, "unknown", "", std::nullopt},
               {Name::Kind::Function, "finish", "bad\xff", Entry + 2}};
  for (const bool High : {true, false}) {
    const char *Stage = High ? "c" : "llvmc";
    SCOPED_TRACE(Stage);
    const auto Fetch = [&](size_t Offset) {
      return takeString(neverd_ir_view_json(Session, Entry, Stage, Offset, 1));
    };
    ASSERT_FALSE(Fetch(0).empty()) << takeString(neverd_last_error(Session));
    const Route Kind = High ? Route::ImageViewC : Route::LLVMC;
    State.rememberFunctionSource(Entry, Kind, First + Last, &Map);
    for (size_t Offset : {1u, 0u, 2u}) {
      SCOPED_TRACE(Offset);
      const auto Json = Fetch(Offset);
      auto Parsed = llvm::json::parse(Json);
      ASSERT_TRUE(static_cast<bool>(Parsed)) << Json;
      const auto *Page = Parsed->getAsObject();
      ASSERT_NE(Page, nullptr);
      EXPECT_EQ(Page->getString("variable_snapshot"), Map.VariableSnapshot);
      const auto *Symbols = Page->getArray("identifier_symbols");
      ASSERT_NE(Symbols, nullptr);
      ASSERT_EQ(Symbols->size(), 2u);
      const auto *Begin = Symbols->front().getAsObject();
      const auto *End = Symbols->back().getAsObject();
      ASSERT_NE(Begin, nullptr);
      ASSERT_NE(End, nullptr);
      EXPECT_EQ(Begin->getString("identifier"), "visit");
      EXPECT_EQ(Begin->getString("address"), neverd::sdk::vaHex(Entry));
      EXPECT_EQ(Begin->getString("symbol"), Map.Names.front().Symbol);
      EXPECT_EQ(End->getString("identifier"), "finish");
      EXPECT_EQ(End->getString("address"), neverd::sdk::vaHex(Entry + 2));
      EXPECT_EQ(End->getString("symbol"), llvm::json::fixUTF8("bad\xff"));
      EXPECT_EQ(Page->getString("text"), Offset == 0   ? First
                                         : Offset == 1 ? Last
                                                       : std::string());
      EXPECT_EQ(Page->getBoolean("complete"), Offset != 0);
      ASSERT_NE(Page->getArray("rows"), nullptr);
      const auto &Rows = *Page->getArray("rows");
      ASSERT_EQ(Rows.size(), Offset < 2 ? 1u : 0u);
      if (!Rows.empty()) {
        const auto *Row = Rows.front().getAsObject();
        ASSERT_NE(Row, nullptr);
        EXPECT_EQ(Row->getString("object_id"),
                  std::string(Stage) + ":" + neverd::sdk::vaHex(Entry) +
                      ":line:" + std::to_string(Offset));
        EXPECT_EQ(Row->getString("mapping_status"), "unmapped");
      }
    }
  }
}

TEST_F(SessionCAPITest, CSourcePagePublishesSpanOccurrencesOnTheOpeningLine) {
  // One anchor covers every line. Its occurrences belong on the line that
  // holds the span's first byte; every later line keeps that anchor's first
  // address. Repeating the set made a page the 32 MiB adapter rejects, which
  // is all the pseudocode view then shows. A page this small still publishes
  // its library region.
  std::string Code;
  for (int I = 0; I < 40; ++I)
    Code.append("\x83\xc0\x01", 3);
  Code.push_back('\xc3');
  const auto Path =
      write("wide-span.elf", makeNativeELF(false, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Entry = neverd_session_entry_addr(Session);
  ASSERT_FALSE(
      takeString(neverd_ir_view_json(Session, Entry, "c", 0, 2048)).empty())
      << takeString(neverd_last_error(Session));
  auto &State = *neverd::sdk::toSession(Session);
  auto *Kept = State.findFunctionSource(
      Entry, neverd::sdk::Session::SourceRoute::ImageViewC);
  ASSERT_NE(Kept, nullptr);
  ASSERT_TRUE(Kept->Map);
  const neverd::LowFunc *Low = State.findLowFunc(Entry);
  ASSERT_NE(Low, nullptr);
  std::vector<neverd::sigs::LibraryOccurrence> Occurrences;
  std::vector<neverd::va_t> Addresses;
  std::set<neverd::va_t> Seen;
  for (const auto &Block : Low->Blocks)
    for (const auto &Boundary : Block.InstructionBoundaries) {
      if (Boundary.FirstOp > Block.Ops.size() ||
          Boundary.OpCount > Block.Ops.size() - Boundary.FirstOp)
        continue;
      for (uint64_t I = Boundary.FirstOp;
           I < Boundary.FirstOp + Boundary.OpCount; ++I) {
        const auto &Op = Block.Ops[I];
        if (Op.Seq < 0 || Op.Addr != Boundary.Address || Boundary.Size == 0)
          continue;
        Occurrences.push_back({Op.Addr, Op.Seq});
        if (Seen.insert(Op.Addr).second)
          Addresses.push_back(Op.Addr);
      }
    }
  ASSERT_GT(Addresses.size(), 1u);
  std::string Text;
  for (neverd::va_t Address : Addresses)
    Text += "v = v + 1; // " + llvm::utohexstr(Address) + "\n";
  const auto PreviousView = Kept->View;
  ASSERT_TRUE(PreviousView);
  Kept->Map->Anchors = {{Entry, {0, Text.size()}, Occurrences}};
  neverd::sigs::LibraryRecognition Match;
  Match.Function = Entry;
  Match.Pack = "wide-span";
  Match.Rule = "opening-line";
  Match.Isolated = true;
  Match.Scope = neverd::sigs::LibraryFeatureScope::InlineExpression;
  Match.Occurrences = Occurrences;
  State.PipeResult.LibraryRecognitions.push_back(std::move(Match));
  neverd::CSourceRegion Region;
  Region.Recognition = State.PipeResult.LibraryRecognitions.size() - 1;
  Region.Mapped = true;
  Region.Spans = {{0, Text.size()}};
  Kept->Map->Regions = {std::move(Region)};
  // Replace the synthetic emission through its owner, which invalidates the
  // physical rows and serialized metadata cached by the first page above.
  const auto Map = *Kept->Map;
  State.rememberFunctionSource(
      Entry, neverd::sdk::Session::SourceRoute::ImageViewC, Text, &Map);
  ASSERT_FALSE(Kept->View);

  const std::string Owned =
      takeString(neverd_ir_view_json(Session, Entry, "c", 0, 2048));
  ASSERT_FALSE(Owned.empty()) << takeString(neverd_last_error(Session));
  ASSERT_TRUE(Kept->View);
  EXPECT_NE(Kept->View, PreviousView);
  EXPECT_LE(Owned.size(), static_cast<size_t>(32 * 1024 * 1024));
  auto Parsed = llvm::json::parse(Owned);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Owned;
  const auto *Page = Parsed->getAsObject();
  ASSERT_NE(Page, nullptr);
  EXPECT_EQ(Page->getString("text"), Text);
  const auto *Regions = Page->getArray("library_regions");
  ASSERT_NE(Regions, nullptr);
  EXPECT_EQ(Regions->size(), 1u);
  const auto *Rows = Page->getArray("rows");
  ASSERT_NE(Rows, nullptr);
  ASSERT_EQ(Rows->size(), Addresses.size());
  const auto addressesOf = [](const llvm::json::Value &Value) {
    std::vector<uint64_t> Result;
    const auto *Row = Value.getAsObject();
    if (!Row)
      return Result;
    const auto *List = Row->getArray("addresses");
    if (!List)
      return Result;
    for (const auto &Item : *List)
      if (const auto Hex = Item.getAsString())
        Result.push_back(std::stoull(Hex->str(), nullptr, 16));
    return Result;
  };
  const auto First = addressesOf(Rows->front());
  ASSERT_EQ(First.size(), Addresses.size());
  EXPECT_EQ(First.front(), Occurrences.front().Address);
  EXPECT_EQ(std::set<uint64_t>(First.begin(), First.end()),
            std::set<uint64_t>(Addresses.begin(), Addresses.end()));
  for (size_t I = 1; I < Rows->size(); ++I) {
    const auto Later = addressesOf((*Rows)[I]);
    ASSERT_EQ(Later.size(), 1u) << I;
    EXPECT_EQ(Later.front(), Occurrences.front().Address);
    EXPECT_EQ((*Rows)[I].getAsObject()->getString("mapping_status"),
              "instruction_anchor");
  }

  // A newly recovered inner computation refines navigation on its own line.
  // The enclosing statement's anchor is retained, but its first address must
  // not crowd out the more precise computation or leak onto that inner row.
  const size_t InnerBegin = Text.find('\n') + 1;
  const size_t InnerEnd = Text.find('\n', InnerBegin) + 1;
  const auto Inner =
      std::find_if(Occurrences.begin(), Occurrences.end(),
                   [&](const auto &O) { return O.Address == Addresses[1]; });
  ASSERT_NE(Inner, Occurrences.end());
  auto NestedMap = *Kept->Map;
  NestedMap.Anchors.push_back({Entry, {InnerBegin, InnerEnd}, {*Inner}});
  State.rememberFunctionSource(
      Entry, neverd::sdk::Session::SourceRoute::ImageViewC, Text, &NestedMap);
  auto Nested = takeView(neverd_ir_view_json(Session, Entry, "c", 0, 2048));
  const auto *NestedRows = Nested.getArray("rows");
  ASSERT_NE(NestedRows, nullptr);
  ASSERT_EQ(NestedRows->size(), Rows->size());
  EXPECT_EQ(addressesOf(NestedRows->front()), First);
  EXPECT_EQ(addressesOf((*NestedRows)[1]), std::vector<uint64_t>{Addresses[1]});
  for (size_t I = 2; I < NestedRows->size(); ++I)
    EXPECT_EQ(addressesOf((*NestedRows)[I]), addressesOf((*Rows)[I]));
  ASSERT_EQ(Kept->Map->Anchors.size(), 2u);
  EXPECT_EQ(Kept->Map->Anchors.front().Occurrences, Occurrences);
}

// One RX segment and one writable table. `leaf` calls `sink` (`ret`) under a
// frame, so the call is not a tail call and `leaf` returns nothing. `caller`
// is not void: eax enters as arg0, one path returns that void call, and the
// other returns arg0. `dispatch` stores into its own table and then jumps
// through it, which cannot be published as a switch.
std::string makePhraseProbeELF() {
  using ELF = llvm::object::ELF64LE;
  using namespace llvm::ELF;
  constexpr uint64_t Base = 0x400000;
  constexpr uint64_t DataOff = 0x2000;
  const size_t HeaderBytes = sizeof(ELF::Ehdr) + 2 * sizeof(ELF::Phdr);
  const uint64_t CodeVA = Base + HeaderBytes;
  const uint64_t DataVA = Base + DataOff;

  std::vector<uint8_t> Code;
  struct Reloc {
    size_t At = 0;
    uint64_t Target = 0;
  };
  std::vector<Reloc> Relocs;
  auto Byte = [&](uint8_t Value) { Code.push_back(Value); };
  auto Imm32 = [&](uint32_t Value) {
    for (int I = 0; I < 4; ++I)
      Code.push_back(static_cast<uint8_t>(Value >> (8 * I)));
  };
  auto Rel32 = [&](uint64_t Target) {
    Relocs.push_back({Code.size(), Target});
    Imm32(0);
  };

  // sink is only `ret`. leaf's frame keeps the call from becoming a tail
  // call, and leaf writes no result. caller copies arg0 into eax, then one
  // path returns the void call and the other returns that arg0.
  const size_t Sink = Code.size();
  Byte(0xC3);
  const size_t Leaf = Code.size();
  Byte(0x55);
  Byte(0x48);
  Byte(0x89);
  Byte(0xE5);
  Byte(0xE8);
  Rel32(CodeVA + Sink);
  Byte(0x5D);
  Byte(0xC3);
  const size_t Caller = Code.size();
  Byte(0x89);
  Byte(0xF8);
  Byte(0x83);
  Byte(0xFE);
  Byte(0x01);
  Byte(0x75);
  Byte(0x05);
  Byte(0xE8);
  Rel32(CodeVA + Leaf);
  Byte(0xC3);
  const size_t Dispatch = Code.size();
  Byte(0x4C);
  Byte(0x8B);
  Byte(0x1D);
  Rel32(DataVA + 8);
  Byte(0x4C);
  Byte(0x89);
  Byte(0x1D);
  Rel32(DataVA);
  Byte(0x41);
  Byte(0x89);
  Byte(0xFA);
  Byte(0x41);
  Byte(0x83);
  Byte(0xE2);
  Byte(0x01);
  Byte(0x48);
  Byte(0x8D);
  Byte(0x05);
  Rel32(DataVA);
  Byte(0x42);
  Byte(0xFF);
  Byte(0x24);
  Byte(0xD0);
  const size_t Case0 = Code.size();
  Byte(0xB8);
  Imm32(1);
  Byte(0xC3);
  const size_t Case1 = Code.size();
  Byte(0xB8);
  Imm32(2);
  Byte(0xC3);
  for (const Reloc &Rel : Relocs) {
    const int32_t Disp =
        static_cast<int32_t>(Rel.Target - (CodeVA + Rel.At + 4));
    for (int I = 0; I < 4; ++I)
      Code[Rel.At + I] =
          static_cast<uint8_t>(static_cast<uint32_t>(Disp) >> (8 * I));
  }

  std::string Bytes(DataOff + 24, '\0');
  std::memcpy(Bytes.data() + HeaderBytes, Code.data(), Code.size());
  auto Write64 = [&](size_t At, uint64_t Value) {
    for (int I = 0; I < 8; ++I)
      Bytes[At + I] = static_cast<char>(static_cast<uint8_t>(Value >> (8 * I)));
  };
  Write64(DataOff, CodeVA + Case0);
  Write64(DataOff + 8, CodeVA + Case1);

  ELF::Ehdr Header{};
  std::memcpy(Header.e_ident, ElfMagic, sizeof(ElfMagic) - 1);
  Header.e_ident[EI_CLASS] = ELFCLASS64;
  Header.e_ident[EI_DATA] = ELFDATA2LSB;
  Header.e_ident[EI_VERSION] = EV_CURRENT;
  Header.e_type = ET_EXEC;
  Header.e_machine = EM_X86_64;
  Header.e_version = EV_CURRENT;
  Header.e_entry = CodeVA + Dispatch;
  Header.e_phoff = sizeof(ELF::Ehdr);
  Header.e_ehsize = sizeof(ELF::Ehdr);
  Header.e_phentsize = sizeof(ELF::Phdr);
  Header.e_phnum = 2;
  Header.e_shentsize = sizeof(ELF::Shdr);
  ELF::Phdr Segments[2]{};
  Segments[0].p_type = PT_LOAD;
  Segments[0].p_flags = PF_R | PF_X;
  Segments[0].p_vaddr = Base;
  Segments[0].p_paddr = Base;
  Segments[0].p_filesz = HeaderBytes + Code.size();
  Segments[0].p_memsz = Segments[0].p_filesz;
  Segments[0].p_align = 0x1000;
  Segments[1].p_type = PT_LOAD;
  Segments[1].p_flags = PF_R | PF_W;
  Segments[1].p_offset = DataOff;
  Segments[1].p_vaddr = DataVA;
  Segments[1].p_paddr = DataVA;
  Segments[1].p_filesz = 24;
  Segments[1].p_memsz = 24;
  Segments[1].p_align = 0x1000;
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  std::memcpy(Bytes.data() + sizeof(Header), Segments, sizeof(Segments));

  Bytes.resize((Bytes.size() + 7) & ~size_t(7), '\0');
  constexpr char NameBytes[] = "\0sink\0leaf\0caller\0dispatch";
  const std::string Names(NameBytes, sizeof(NameBytes));
  std::array<ELF::Sym, 5> Symbols{};
  auto Bind = [&](size_t Index, uint32_t Name, size_t Start, size_t End) {
    Symbols[Index].st_name = Name;
    Symbols[Index].setBindingAndType(STB_GLOBAL, STT_FUNC);
    Symbols[Index].st_shndx = 1;
    Symbols[Index].st_value = CodeVA + Start;
    Symbols[Index].st_size = End - Start;
  };
  Bind(1, 1, Sink, Leaf);
  Bind(2, 6, Leaf, Caller);
  Bind(3, 11, Caller, Dispatch);
  Bind(4, 18, Dispatch, Code.size());
  std::array<ELF::Shdr, 6> Sections{};
  Sections[1].sh_name = 1;
  Sections[1].sh_type = SHT_PROGBITS;
  Sections[1].sh_flags = SHF_ALLOC | SHF_EXECINSTR;
  Sections[1].sh_addr = CodeVA;
  Sections[1].sh_offset = HeaderBytes;
  Sections[1].sh_size = Code.size();
  Sections[1].sh_addralign = 1;
  Sections[2].sh_name = 7;
  Sections[2].sh_type = SHT_PROGBITS;
  Sections[2].sh_flags = SHF_ALLOC | SHF_WRITE;
  Sections[2].sh_addr = DataVA;
  Sections[2].sh_offset = DataOff;
  Sections[2].sh_size = 24;
  Sections[2].sh_addralign = 8;
  Sections[3].sh_name = 13;
  Sections[3].sh_type = SHT_SYMTAB;
  Sections[3].sh_offset = Bytes.size();
  Sections[3].sh_size = sizeof(Symbols);
  Sections[3].sh_link = 4;
  Sections[3].sh_info = 1;
  Sections[3].sh_addralign = 8;
  Sections[3].sh_entsize = sizeof(ELF::Sym);
  Bytes.append(reinterpret_cast<const char *>(Symbols.data()), sizeof(Symbols));
  Sections[4].sh_name = 21;
  Sections[4].sh_type = SHT_STRTAB;
  Sections[4].sh_offset = Bytes.size();
  Sections[4].sh_size = Names.size();
  Sections[4].sh_addralign = 1;
  Bytes += Names;
  constexpr char SectionNames[] = "\0.text\0.data\0.symtab\0.strtab\0.shstrtab";
  Sections[5].sh_name = 29;
  Sections[5].sh_type = SHT_STRTAB;
  Sections[5].sh_offset = Bytes.size();
  Sections[5].sh_size = sizeof(SectionNames);
  Sections[5].sh_addralign = 1;
  Bytes.append(SectionNames, sizeof(SectionNames));
  Bytes.resize((Bytes.size() + 7) & ~size_t(7), '\0');
  Header.e_shoff = Bytes.size();
  Header.e_shnum = Sections.size();
  Header.e_shstrndx = 5;
  Bytes.append(reinterpret_cast<const char *>(Sections.data()),
               sizeof(Sections));
  std::memcpy(Bytes.data(), &Header, sizeof(Header));
  return Bytes;
}

TEST_F(SessionCAPITest, DecompiledPageOmitsUnknownAndUnresolved) {
  // The page the pseudocode view paints. A plain return has source text and
  // none of the decompiler's unknown or unresolved errors.
  const auto Path = write("plain-return.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Owned =
      takeString(neverd_ir_view_json(Session, Entry, "c", 0, 256));
  ASSERT_FALSE(Owned.empty()) << takeString(neverd_last_error(Session));
  auto Parsed = llvm::json::parse(Owned);
  ASSERT_TRUE(static_cast<bool>(Parsed)) << Owned;
  const auto Text = Parsed->getAsObject()->getString("text");
  ASSERT_TRUE(Text && !Text->empty()) << Owned;
  for (const char *Phrase :
       {"unknown register", "unknown value", "unknown return value",
        "unresolved indirect branch",
        "Engine result exceeds the 32 MiB adapter budget",
        "Engine result exceeds the adapter budget"})
    EXPECT_EQ(Owned.find(Phrase), std::string::npos) << Phrase << "\n" << Owned;
}

TEST_F(SessionCAPITest, VoidReturnAndUnprovedBranchOmitThePhrases) {
  // The page path, on a void callee returned from a non-void function and on
  // an indirect branch whose targets are not published.
  const auto Path = write("phrase-probe.elf", makePhraseProbeELF());
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto PageOf = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, Name);
    EXPECT_GE(Index, 0) << Name << "\n"
                        << takeString(neverd_last_error(Session));
    if (Index < 0)
      return std::string();
    const auto Owned = takeString(neverd_ir_view_json(
        Session, neverd_func_entry(Session, Index), "c", 0, 2048));
    EXPECT_FALSE(Owned.empty()) << Name << "\n"
                                << takeString(neverd_last_error(Session));
    return Owned;
  };
  const std::string LeafPage = PageOf("leaf");
  const std::string Caller = PageOf("caller");
  const std::string Dispatch = PageOf("dispatch");
  for (const char *Phrase :
       {"unknown register", "unknown value", "unknown return value",
        "unresolved indirect branch",
        "Engine result exceeds the 32 MiB adapter budget",
        "Engine result exceeds the adapter budget"}) {
    EXPECT_EQ(LeafPage.find(Phrase), std::string::npos) << Phrase << "\n"
                                                        << LeafPage;
    EXPECT_EQ(Caller.find(Phrase), std::string::npos) << Phrase << "\n"
                                                      << Caller;
    EXPECT_EQ(Dispatch.find(Phrase), std::string::npos) << Phrase << "\n"
                                                        << Dispatch;
  }
  auto ParsedLeaf = llvm::json::parse(LeafPage);
  auto ParsedCaller = llvm::json::parse(Caller);
  auto ParsedDispatch = llvm::json::parse(Dispatch);
  ASSERT_TRUE(static_cast<bool>(ParsedLeaf)) << LeafPage;
  ASSERT_TRUE(static_cast<bool>(ParsedCaller)) << Caller;
  ASSERT_TRUE(static_cast<bool>(ParsedDispatch)) << Dispatch;
  const auto LeafText = ParsedLeaf->getAsObject()->getString("text");
  const auto CallerText = ParsedCaller->getAsObject()->getString("text");
  const auto DispatchText = ParsedDispatch->getAsObject()->getString("text");
  ASSERT_TRUE(LeafText && !LeafText->empty()) << LeafPage;
  ASSERT_TRUE(CallerText && !CallerText->empty()) << Caller;
  ASSERT_TRUE(DispatchText && !DispatchText->empty()) << Dispatch;
  // leaf returns nothing. caller is a non-void function and returns that
  // call. An assignment of the call, or a fail-closed trap in its place,
  // does not count.
  EXPECT_NE(LeafText->find("void leaf("), llvm::StringRef::npos)
      << LeafText->str();
  EXPECT_EQ(CallerText->find("void caller("), llvm::StringRef::npos)
      << CallerText->str();
  EXPECT_NE(CallerText->find("return leaf("), llvm::StringRef::npos)
      << CallerText->str();
  EXPECT_NE(DispatchText->find("indirect targets not proved at 0x"),
            llvm::StringRef::npos)
      << DispatchText->str();
}

TEST_F(SessionCAPITest, WholeProgramCDecompileEmitsEveryLoadedFunction) {
  // Fresh session, default C, one body for each function the loader listed.
  const auto Path = write("all-funcs.elf", makePhraseProbeELF());
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int Count = neverd_func_count(Session);
  ASSERT_GT(Count, 1);
  std::vector<std::pair<std::string, uint64_t>> Functions;
  Functions.reserve(static_cast<size_t>(Count));
  for (int Index = 0; Index < Count; ++Index) {
    const uint64_t Entry = neverd_func_entry(Session, Index);
    std::string Name = takeString(neverd_func_name(Session, Index));
    if (Name.empty())
      Name = "sub_" + llvm::utohexstr(Entry);
    Functions.emplace_back(std::move(Name), Entry);
  }
  const std::string Source = takeString(
      neverd_decompile_all(Session, Path.c_str(), /*UseLlvmRoute=*/0, 0, 0));
  ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
  for (const char *Phrase :
       {"unknown register", "unknown value", "unknown return value",
        "unresolved indirect branch", "0 /* unknown */",
        "Engine result exceeds the 32 MiB adapter budget",
        "Engine result exceeds the adapter budget", "neverd.not-decompiled"})
    EXPECT_EQ(Source.find(Phrase), std::string::npos) << Phrase << "\n"
                                                      << Source;
  const auto BodyOf = [&](llvm::StringRef Name) {
    const std::string Token = (Name + "(").str();
    size_t At = 0;
    int Bodies = 0;
    while ((At = Source.find(Token, At)) != std::string::npos) {
      const size_t Line = Source.rfind('\n', At) == std::string::npos
                              ? 0
                              : Source.rfind('\n', At) + 1;
      const size_t LineEnd = Source.find('\n', At);
      const llvm::StringRef Header(
          Source.data() + At,
          (LineEnd == std::string::npos ? Source.size() : LineEnd) - At);
      const bool OpensHere = Header.contains("{");
      const bool OpensNext =
          !OpensHere && LineEnd != std::string::npos &&
          llvm::StringRef(Source.data() + LineEnd, Source.size() - LineEnd)
              .ltrim("\r\n \t")
              .starts_with("{");
      if (At - Line < 80 && (OpensHere || OpensNext))
        ++Bodies;
      At += Token.size();
    }
    return Bodies;
  };
  for (const auto &[Name, Entry] : Functions) {
    EXPECT_EQ(BodyOf(Name), 1)
        << Name << " at 0x" << llvm::utohexstr(Entry) << "\n"
        << Source;
  }
}

TEST_F(SessionCAPITest, IntrinsicSourcePagesKeepTheExecutedInstruction) {
  // Preserve RBX, query leaf 7/subleaf 1, and return EBX. The packed primary
  // result is dead: navigation must follow the CPUID itself after cleanup.
  // CLI/STI have no value output but must keep their own effect anchors.
  const std::string Code("\x53\xb8\x07\0\0\0\xb9\x01\0\0\0\x0f\xa2"
                         "\x89\xd8\xfa\xfb\x5b\xc3",
                         19);
  const auto Path =
      write("cpuid-navigation.elf", makeNativeELF(false, 0x400000, {}, Code));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const uint64_t Entry = neverd_session_entry_addr(Session);
  for (const char *Stage : {"c", "llvmc", "source", "high"}) {
    SCOPED_TRACE(Stage);
    auto Page = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 1000));
    const auto Text = Page.getString("text");
    ASSERT_TRUE(Text);
    ASSERT_NE(Text->find("cpuid"), llvm::StringRef::npos);
    const auto *Rows = Page.getArray("rows");
    ASSERT_NE(Rows, nullptr);
    bool QueryMapped = false, CliMapped = false, StiMapped = false;
    size_t Begin = 0;
    for (const auto &Value : *Rows) {
      const size_t End = Text->find('\n', Begin);
      const auto Line = Text->slice(Begin, End);
      Begin = End == llvm::StringRef::npos ? Text->size() : End + 1;
      const auto *Row = Value.getAsObject();
      ASSERT_NE(Row, nullptr);
      const auto *Addresses = Row->getArray("addresses");
      ASSERT_NE(Addresses, nullptr);
      for (const auto &Address : *Addresses)
        if (const auto Hex = Address.getAsString()) {
          const auto Address = std::stoull(Hex->str(), nullptr, 16);
          QueryMapped |= Line.contains("cpuid") && Address == Entry + 11;
          CliMapped |= (Line.contains("cli") || Line.contains("_disable")) &&
                       Address == Entry + 15;
          StiMapped |= (Line.contains("sti") || Line.contains("_enable")) &&
                       Address == Entry + 16;
        }
    }
    EXPECT_TRUE(QueryMapped) << Text->str();
    EXPECT_TRUE(CliMapped) << Text->str();
    EXPECT_TRUE(StiMapped) << Text->str();
  }
}

TEST_F(SessionCAPITest, DialectNavigationMapsOnlyTheReturnRowAcrossPages) {
  const std::pair<const char *, const char *> Cases[] = {
      {"cpp", "_ZN4Demo4workEi"},
      {"rust", "_RNvCs8vGhbR5OvgK_13rust_eh_probe4main"},
      {"go", "runtime.deferreturn"}};
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64 ? "aarch64" : "x64");
    const uint64_t Base = AArch64 ? 0xffff800000400000ULL : 0x400000;
    for (const auto &[Dialect, Symbol] : Cases) {
      SCOPED_TRACE(Dialect);
      const auto Path = write("dialect-anchors.elf",
                              makeNamedNativeELF(Symbol, Base, AArch64));
      ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
      const auto Entry = neverd_session_entry_addr(Session);
      const auto Return = Entry + (AArch64 ? 4 : 5);
      for (const char *Stage : {Dialect, "source"}) {
        SCOPED_TRACE(Stage);
        const auto Full =
            takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 2048));
        ASSERT_EQ(Full.getString("dialect"), Dialect);
        ASSERT_EQ(Full.getString("mapping_status"), "instruction_anchors");
        ASSERT_TRUE(Full.getString("text"));
        const auto *ExpectedRows = Full.getArray("rows");
        ASSERT_NE(ExpectedRows, nullptr);
        std::string Text;
        llvm::json::Array Rows;
        size_t Offset = 0, Mapped = 0, Unmapped = 0;
        for (;;) {
          const auto Page =
              takeView(neverd_ir_view_json(Session, Entry, Stage, Offset, 1));
          ASSERT_TRUE(Page.getString("text"));
          EXPECT_EQ(Page.getInteger("byte_offset"), Text.size());
          const auto Line = *Page.getString("text");
          Text += Line.str();
          const auto *PageRows = Page.getArray("rows");
          ASSERT_NE(PageRows, nullptr);
          ASSERT_EQ(PageRows->size(), 1u);
          const auto *Row = PageRows->front().getAsObject();
          ASSERT_NE(Row, nullptr);
          const auto *Addresses = Row->getArray("addresses");
          ASSERT_NE(Addresses, nullptr);
          if (Line.trim().starts_with("return ")) {
            ASSERT_EQ(Addresses->size(), 1u) << Line.str();
            ASSERT_TRUE(Addresses->front().getAsString());
            EXPECT_EQ(std::stoull(Addresses->front().getAsString()->str(),
                                  nullptr, 16),
                      Return);
            EXPECT_EQ(Row->getString("mapping_status"), "instruction_anchor");
            ++Mapped;
          } else {
            EXPECT_TRUE(Addresses->empty()) << Line.str();
            EXPECT_EQ(Row->getString("mapping_status"), "unmapped");
            ++Unmapped;
          }
          Rows.push_back(PageRows->front());
          if (Page.getBoolean("complete").value_or(false))
            break;
          ASSERT_TRUE(Page.getInteger("next_offset"));
          Offset = *Page.getInteger("next_offset");
          ASSERT_LT(Offset, 1000u);
        }
        EXPECT_EQ(Mapped, 1u);
        EXPECT_GT(Unmapped, 0u);
        EXPECT_EQ(Text, *Full.getString("text"));
        EXPECT_EQ(Rows, *ExpectedRows);
      }
    }
  }
}

TEST_F(SessionCAPITest, SourceViewsReadInTheProgramsLanguages) {
  // Pages of two lines reassemble the whole text; the first page says what
  // the text reads in, and each page the source names on it.
  std::vector<llvm::json::Object> SourceNames;
  auto Assemble = [&](neverd_va_t Entry, const char *Stage,
                      llvm::json::Object &First) {
    std::string Text;
    size_t Offset = 0;
    SourceNames.clear();
    for (;;) {
      auto Page =
          takeView(neverd_ir_view_json(Session, Entry, Stage, Offset, 2));
      EXPECT_EQ(Page.getString("representation"), Stage);
      if (Offset == 0)
        First = Page;
      if (const auto *Names = Page.getArray("source_names"))
        for (const auto &Name : *Names)
          if (const auto *Object = Name.getAsObject())
            SourceNames.push_back(*Object);
      if (!Page.getString("text"))
        return Text;
      EXPECT_EQ(Page.getInteger("byte_offset"), Text.size());
      Text += Page.getString("text")->str();
      if (Page.getBoolean("complete").value_or(false))
        return Text;
      const auto Next = Page.getInteger("next_offset");
      if (!Next || *Next <= static_cast<int64_t>(Offset) || *Next > 10000)
        return Text;
      Offset = static_cast<size_t>(*Next);
    }
  };
  auto Languages = [&] {
    std::vector<std::string> Result;
    auto Headers = takeView(neverd_headers_json(Session));
    if (const auto *Language = Headers.getObject("language"))
      if (const auto *Pseudocode = Language->getArray("pseudocode"))
        for (const auto &Key : *Pseudocode)
          Result.push_back(Key.getAsString().value_or("").str());
    return Result;
  };

  // A C program's pseudocode is C; Rust and Go are not offered for it.
  const std::string CPath =
      write("mapped.elf", makeNativeELF(/*AArch64=*/false, 0x400000));
  ASSERT_EQ(neverd_session_load(Session, CPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(Languages(), std::vector<std::string>({"c"}));
  const auto CEntry = neverd_session_entry_addr(Session);
  llvm::json::Object CPage, SourcePage, Refused;
  const std::string C = Assemble(CEntry, "c", CPage);
  ASSERT_FALSE(C.empty()) << takeString(neverd_last_error(Session));
  EXPECT_EQ(CPage.getString("dialect"), "c");
  EXPECT_EQ(Assemble(CEntry, "source", SourcePage), C);
  EXPECT_EQ(SourcePage.getString("dialect"), "c");
  for (const char *Stage : {"rust", "go"}) {
    Assemble(CEntry, Stage, Refused);
    EXPECT_EQ(Refused.getString("mapping_status"),
              "unsupported_representation");
    ASSERT_TRUE(Refused.getString("reason"));
    EXPECT_NE(Refused.getString("reason")->find("reads in C"),
              llvm::StringRef::npos);
  }

  // C++ without a runtime import is still recognized by a complete symbol.
  const std::string CppPath =
      write("cpp.elf", makeNamedNativeELF("_ZN4Demo4workEi"));
  ASSERT_EQ(neverd_session_load(Session, CppPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(Languages(), std::vector<std::string>({"c", "cpp"}));
  const auto CppEntry = neverd_session_entry_addr(Session);
  llvm::json::Object CppPage;
  const std::string Cpp = Assemble(CppEntry, "source", CppPage);
  EXPECT_EQ(CppPage.getString("dialect"), "cpp");
  EXPECT_NE(Cpp.find("Demo::work("), std::string::npos) << Cpp;
  EXPECT_EQ(Assemble(CppEntry, "cpp", CppPage), Cpp);
  const std::string PlainC = Assemble(CppEntry, "c", CPage);
  EXPECT_EQ(CPage.getString("dialect"), "c");
  EXPECT_NE(PlainC.find("Demo_work("), std::string::npos) << PlainC;

  // A Rust program reads its Rust functions as Rust, named as Rust names
  // them, and offers C beside it but not Go.
  const std::string RustPath = write(
      "rust.elf", makeNamedNativeELF("_RNvCs8vGhbR5OvgK_13rust_eh_probe4main"));
  ASSERT_EQ(neverd_session_load(Session, RustPath.c_str()), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(Languages(), std::vector<std::string>({"c", "rust"}));
  const auto RustEntry = neverd_session_entry_addr(Session);
  llvm::json::Object RustPage, GoPage;
  const std::string Rust = Assemble(RustEntry, "source", RustPage);
  EXPECT_EQ(RustPage.getString("dialect"), "rust");
  EXPECT_NE(Rust.find("unsafe fn rust_eh_probe::main("), std::string::npos)
      << Rust;
  ASSERT_NE(RustPage.getArray("unread"), nullptr);
  ASSERT_NE(RustPage.getArray("source_names"), nullptr);
  bool Named = false;
  for (const auto &Name : SourceNames) {
    const auto Begin = Name.getInteger("begin_byte");
    const auto End = Name.getInteger("end_byte");
    ASSERT_TRUE(Begin && End && *Begin < *End &&
                static_cast<size_t>(*End) <= Rust.size());
    Named |=
        Name.getString("symbol") == "_RNvCs8vGhbR5OvgK_13rust_eh_probe4main" &&
        Rust.substr(*Begin, *End - *Begin) == "rust_eh_probe::main";
  }
  EXPECT_TRUE(Named);
  // The prelude ends where the spelled definition begins, at a line start.
  if (const auto *Prelude = RustPage.getObject("prelude")) {
    const auto End = Prelude->getInteger("end_byte");
    ASSERT_TRUE(End);
    ASSERT_GT(*End, 0);
    ASSERT_LT(static_cast<size_t>(*End), Rust.size());
    EXPECT_EQ(Rust[*End - 1], '\n');
  }
  EXPECT_EQ(Assemble(RustEntry, "rust", RustPage), Rust);
  Assemble(RustEntry, "go", GoPage);
  EXPECT_EQ(GoPage.getString("mapping_status"), "unsupported_representation");

  // Bytecode has no native source to spell.
  const std::string Contract = write("mapped.evm", "600160020100");
  ASSERT_EQ(neverd_session_load(Session, Contract.c_str()), 1);
  for (const char *Stage : {"source", "rust", "go"}) {
    auto Unsupported = takeView(neverd_ir_view_json(Session, 0, Stage, 0, 2));
    EXPECT_EQ(Unsupported.getString("mapping_status"),
              "unsupported_architecture");
  }
}

TEST_F(SessionCAPITest,
       IRViewRejectsInvalidPagesAndReportsUnsupportedMappings) {
  EXPECT_EQ(neverd_ir_view_json(Session, 0, "low", 0, 0), nullptr);
  EXPECT_FALSE(takeString(neverd_last_error(Session)).empty());
  EXPECT_EQ(neverd_ir_view_json(Session, 0, nullptr, 0, 1), nullptr);
  EXPECT_EQ(neverd_ir_view_json(Session, 0, "med", 0, 2049), nullptr);
  const std::string Path = write("mapped.evm", "600160020100");
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  auto VM = takeView(neverd_ir_view_json(Session, 0, "low", 0, 2));
  EXPECT_EQ(VM.getString("mapping_status"), "unsupported_architecture");
  EXPECT_TRUE(VM.getArray("rows")->empty());
  EXPECT_FALSE(VM.getString("text"));
  auto High = takeView(neverd_ir_view_json(Session, 0, "high", 0, 2));
  EXPECT_EQ(High.getString("mapping_status"), "unsupported_architecture");
  EXPECT_TRUE(High.getArray("rows")->empty());
  // Bytecode shows its whole LLVM module (neverd_ir_llvm); only native code
  // pages one function's.
  for (const char *Stage : {"c", "llvmc", "llvm"}) {
    auto Unsupported = takeView(neverd_ir_view_json(Session, 0, Stage, 0, 2));
    EXPECT_EQ(Unsupported.getString("mapping_status"),
              "unsupported_architecture");
    EXPECT_TRUE(Unsupported.getArray("rows")->empty());
  }
}

TEST_F(SessionCAPITest, LibrarySourcePagesPreserveTextAndReloadEvidence) {
  const auto Path =
      (std::filesystem::path(NEVERD_LIBRARY_FIXTURE_DIR) / "accessors-inline.o")
          .string();
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  int Index = neverd_func_find_by_name(Session, "_nd_vector_u32_data_inline");
  if (Index < 0)
    Index = neverd_func_find_by_name(Session, "nd_vector_u32_data_inline");
  ASSERT_GE(Index, 0);
  const auto Entry = neverd_func_entry(Session, Index);
  auto Before = takeView(neverd_ir_view_json(Session, Entry, "c", 0, 2048));
  ASSERT_NE(Before.getArray("library_regions"), nullptr);
  EXPECT_TRUE(Before.getArray("library_regions")->empty());
  const auto Rule = (std::filesystem::path(NEVERD_LIBRARY_FEATURE_DIR) /
                     "libcxx-23git-arm64-macos-abi1-alternate-clang22.json")
                        .string();
  ASSERT_GE(neverd_apply_signature_file(Session, Rule.c_str()), 0)
      << takeString(neverd_last_error(Session));
  for (const char *Stage : {"c", "llvmc"}) {
    SCOPED_TRACE(Stage);
    const std::string Original = takeString(
        std::strcmp(Stage, "c") == 0 ? neverd_decompile(Session, Entry)
                                     : neverd_decompile_llvm(Session, Entry));
    ASSERT_FALSE(Original.empty()) << takeString(neverd_last_error(Session));
    std::string Assembled;
    size_t Offset = 0;
    std::string RegionID;
    for (;;) {
      auto Page =
          takeView(neverd_ir_view_json(Session, Entry, Stage, Offset, 2));
      EXPECT_TRUE(Page.getString("mapping_status") == "library_regions" ||
                  Page.getString("mapping_status") == "instruction_anchors");
      EXPECT_EQ(Page.getInteger("byte_offset"), Assembled.size());
      ASSERT_TRUE(Page.getString("text"));
      Assembled += Page.getString("text")->str();
      const auto *Regions = Page.getArray("library_regions");
      ASSERT_NE(Regions, nullptr);
      ASSERT_EQ(Regions->size(), 1u);
      const auto *Region = Regions->front().getAsObject();
      ASSERT_NE(Region, nullptr);
      EXPECT_EQ(Region->getString("rule_id"), "libcxx.vector-u32.data");
      EXPECT_EQ(Region->getString("scope"), "inline-expression");
      EXPECT_EQ(Region->getString("linkage_name"), "");
      EXPECT_EQ(Region->getBoolean("foldable"), true);
      ASSERT_TRUE(Region->getString("id"));
      if (RegionID.empty())
        RegionID = Region->getString("id")->str();
      EXPECT_EQ(Region->getString("id"), RegionID);
      ASSERT_NE(Region->getArray("occurrences"), nullptr);
      EXPECT_FALSE(Region->getArray("occurrences")->empty());
      ASSERT_NE(Region->getArray("spans"), nullptr);
      EXPECT_FALSE(Region->getArray("spans")->empty());
      if (Page.getBoolean("complete").value_or(false))
        break;
      ASSERT_TRUE(Page.getInteger("next_offset"));
      Offset = *Page.getInteger("next_offset");
      ASSERT_LT(Offset, 10000u);
    }
    EXPECT_EQ(Assembled, Original);
  }
  std::filesystem::create_directories(Directory / "features" / "rules");
  const auto BadRule = write("features/rules/broken.json", "{}");
  EXPECT_EQ(neverd_apply_signature_file(Session, BadRule.c_str()), -1);
  auto Preserved = takeView(neverd_ir_view_json(Session, Entry, "c", 0, 2048));
  ASSERT_NE(Preserved.getArray("library_regions"), nullptr);
  EXPECT_EQ(Preserved.getArray("library_regions")->size(), 1u);
  const auto EmptyRoot = Directory / "empty-signature-tree";
  std::filesystem::create_directories(EmptyRoot);
  ASSERT_GE(neverd_auto_apply_signatures(Session, EmptyRoot.string().c_str()),
            0);
  auto Withdrawn = takeView(neverd_ir_view_json(Session, Entry, "c", 0, 2048));
  ASSERT_NE(Withdrawn.getArray("library_regions"), nullptr);
  EXPECT_TRUE(Withdrawn.getArray("library_regions")->empty());
  EXPECT_EQ(Withdrawn.getString("text"), Before.getString("text"));
}

std::string makeAnalysisCacheELF(bool Floating) {
  std::string Code(0x50, '\xcc');
  for (unsigned From : {0u, 0x10u}) {
    Code[From] = '\xe8';
    Code[From + 1] = 0x40 - From - 5;
    Code[From + 2] = Code[From + 3] = Code[From + 4] = 0;
    Code[From + 5] = '\xc3';
  }
  if (Floating)
    Code.replace(0x40, 3, "\xd9\xe8\xc3", 3);
  else
    Code.replace(0x40, 6, "\xb8\x07\x00\x00\x00\xc3", 6);
  return makeNativeELF(false, 0x400000, {}, Code);
}

neverd_va_t seedAnalysisCacheSymbols(neverd_session_t Session) {
  auto &State = *neverd::sdk::toSession(Session);
  const auto Entry = neverd_session_entry_addr(Session);
  for (unsigned Offset : {0u, 0x10u, 0x40u})
    State.Img.Symbols.push_back(neverd::Symbol::makeFunc(Entry + Offset, 6));
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  return Entry;
}

TEST_F(SessionCAPITest, NativeIRQueriesPrepareOnlyTheirRequestedFunction) {
  for (bool AArch64 : {false, true}) {
    SCOPED_TRACE(AArch64);
    std::string Code(0x50, '\0');
    for (unsigned Offset : {0u, 0x10u, 0x40u})
      if (AArch64)
        Code.replace(Offset, 8, "\xe0\x00\x80\x52\xc0\x03\x5f\xd6", 8);
      else
        Code.replace(Offset, 6, "\xb8\x07\x00\x00\x00\xc3", 6);
    const auto Path =
        write("fresh-ir.elf", makeNativeELF(AArch64, 0x400000, {}, Code));
    const auto Load = [&] {
      neverd_session_destroy(Session);
      Session = neverd_session_create();
      EXPECT_NE(Session, nullptr);
      EXPECT_EQ(neverd_session_load(Session, Path.c_str()), 1);
      auto &State = *neverd::sdk::toSession(Session);
      const auto Entry = neverd_session_entry_addr(Session);
      for (unsigned Offset : {0u, 0x10u, 0x40u})
        State.Img.Symbols.push_back(
            neverd::Symbol::makeFunc(Entry + Offset, AArch64 ? 8 : 6));
      neverd::sdk::SessionTestAccess::resetFunctions(State);
      return Entry;
    };
    for (const char *Stage : {"low", "med", "high", "llvm", "cfg"})
      for (bool Paged : {false, true}) {
        if (Paged && std::strcmp(Stage, "cfg") == 0)
          continue;
        SCOPED_TRACE(Stage);
        SCOPED_TRACE(Paged);
        const auto Read = [&](neverd_va_t Entry) {
          if (Paged)
            return takeString(
                neverd_ir_view_json(Session, Entry, Stage, 0, 2048));
          if (std::strcmp(Stage, "low") == 0)
            return takeString(neverd_ir_low(Session, Entry));
          if (std::strcmp(Stage, "med") == 0)
            return takeString(neverd_ir_med(Session, Entry));
          if (std::strcmp(Stage, "high") == 0)
            return takeString(neverd_ir_high(Session, Entry));
          if (std::strcmp(Stage, "llvm") == 0)
            return takeString(neverd_ir_llvm(Session, Entry));
          return takeString(neverd_cfg_json(Session, Entry));
        };
        const auto Entry = Load();
        ASSERT_EQ(neverd_prepare_function_view(Session, Entry, Stage), 1);
        const auto Prepared = Read(Entry);
        ASSERT_FALSE(Prepared.empty());
        ASSERT_EQ(neverd_prepare_function_view(Session, Entry + 0x10, Stage),
                  1);
        const auto Other = Read(Entry + 0x10);
        ASSERT_FALSE(Other.empty());

        Load();
        auto &State = *neverd::sdk::toSession(Session);
        EXPECT_EQ(Read(Entry), Prepared);
        EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Entry});
        EXPECT_EQ(State.PipeResult.LowFuncs.size(), 1u);
        const auto *Low = State.findLowFunc(Entry);
        EXPECT_NE(Low, nullptr);
        EXPECT_EQ(Read(Entry), Prepared);
        EXPECT_EQ(State.findLowFunc(Entry), Low);
        if (std::strcmp(Stage, "cfg") == 0 || std::strcmp(Stage, "low") == 0) {
          EXPECT_TRUE(State.PipeResult.MedIRDeferred);
          EXPECT_TRUE(State.PipeResult.MedFuncs.empty());
        } else if (std::strcmp(Stage, "high") != 0) {
          EXPECT_TRUE(State.PipeResult.HighIRDeferred);
          EXPECT_TRUE(State.PipeResult.HighFuncs.empty());
        }
        EXPECT_EQ(Read(Entry + 0x10), Other);
        EXPECT_EQ(State.OnlyFunctionEntries,
                  (std::set<neverd::va_t>{Entry + 0x10}));
        EXPECT_EQ(State.findLowFunc(Entry), nullptr);
        EXPECT_EQ(State.PipeResult.LowFuncs.size(), 1u);

        // An explicitly completed whole-image analysis remains authoritative.
        Load();
        auto &Whole = *neverd::sdk::toSession(Session);
        ASSERT_EQ(neverd_session_analyze(Session), 1);
        ASSERT_TRUE(Whole.OnlyFunctionEntries.empty());
        const auto WholeCount = Whole.PipeResult.LowFuncs.size();
        ASSERT_GT(WholeCount, 1u);
        const auto *Kept = Whole.findLowFunc(Entry + 0x40);
        EXPECT_NE(Kept, nullptr);
        EXPECT_FALSE(Read(Entry).empty());
        EXPECT_FALSE(Read(Entry + 0x10).empty());
        EXPECT_TRUE(Whole.OnlyFunctionEntries.empty());
        EXPECT_EQ(Whole.PipeResult.LowFuncs.size(), WholeCount);
        EXPECT_EQ(Whole.findLowFunc(Entry + 0x40), Kept);
      }
  }
}

TEST_F(SessionCAPITest,
       NativeAnalysisViewsDeferOnlyHighIRAndPreserveLaterSource) {
  for (bool Floating : {false, true}) {
    SCOPED_TRACE(Floating);
    const auto Path = write(Floating ? "deferred-floating.elf" : "deferred.elf",
                            makeAnalysisCacheELF(Floating));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const auto Entry = seedAnalysisCacheSymbols(Session);
    auto &State = *neverd::sdk::toSession(Session);
    neverd::sdk::SessionTestAccess::selectFunction(State, Entry);
    ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
    const auto analysisViews = [&] {
      return std::array{
          takeString(neverd_ir_low(Session, Entry)),
          takeString(neverd_ir_med(Session, Entry)),
          takeString(neverd_cfg_json(Session, Entry)),
          takeString(neverd_ir_view_json(Session, Entry, "low", 0, 2048)),
          takeString(neverd_ir_view_json(Session, Entry, "med", 0, 2048))};
    };
    const auto AnalysisViews = analysisViews();
    for (const auto &Text : AnalysisViews)
      ASSERT_FALSE(Text.empty()) << takeString(neverd_last_error(Session));
    const auto Source = takeString(neverd_decompile(Session, Entry));
    const auto LLVM = takeString(neverd_decompile_llvm(Session, Entry));
    const auto IR = takeString(neverd_ir_llvm(Session, Entry));
    ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
    ASSERT_FALSE(LLVM.empty()) << takeString(neverd_last_error(Session));
    ASSERT_FALSE(IR.empty()) << takeString(neverd_last_error(Session));
    for (const char *View : {"med", "llvm", "llvmc"}) {
      SCOPED_TRACE(View);
      neverd::sdk::SessionTestAccess::selectFunction(State, Entry);
      ASSERT_EQ(neverd_prepare_function_view(Session, Entry, View), 1);
      ASSERT_TRUE(State.PipeResult.HighIRDeferred);
      ASSERT_TRUE(State.PipeResult.HighFuncs.empty());
      const auto *Low = State.findLowFunc(Entry);
      ASSERT_NE(Low, nullptr);
      const auto Facts =
          neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache);
      EXPECT_EQ(analysisViews(), AnalysisViews);
      EXPECT_EQ(takeString(neverd_ir_llvm(Session, Entry)), IR);
      EXPECT_EQ(takeString(neverd_decompile_llvm(Session, Entry)), LLVM);
      EXPECT_TRUE(State.PipeResult.HighIRDeferred);
      EXPECT_TRUE(State.PipeResult.HighFuncs.empty());
      EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);
      EXPECT_FALSE(State.PipeResult.HighIRDeferred);
      EXPECT_FALSE(State.PipeResult.HighFuncs.empty());
      EXPECT_EQ(State.findLowFunc(Entry), Low);
      EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
                Facts);
      EXPECT_EQ(analysisViews(), AnalysisViews);
      EXPECT_EQ(takeString(neverd_ir_llvm(Session, Entry)), IR);
      EXPECT_EQ(takeString(neverd_decompile_llvm(Session, Entry)), LLVM);
      ASSERT_EQ(neverd_prepare_function_view(Session, Entry + 0x10, View), 1);
      EXPECT_TRUE(State.PipeResult.HighIRDeferred);
      EXPECT_EQ(State.findLowFunc(Entry), nullptr);
      EXPECT_NE(State.findLowFunc(Entry + 0x10), nullptr);
    }
    // Preparation, the whole LowIR text and the paged view must each be
    // usable first, without invoking source stack or ABI recovery.
    for (unsigned First = 0; First != 3; ++First) {
      neverd::sdk::SessionTestAccess::selectFunction(State, Entry);
      if (First == 0) {
        ASSERT_EQ(neverd_prepare_function_view(Session, Entry, "low"), 1);
      } else if (First == 1) {
        EXPECT_EQ(takeString(neverd_ir_low(Session, Entry)), AnalysisViews[0]);
      } else {
        EXPECT_EQ(
            takeString(neverd_ir_view_json(Session, Entry, "low", 0, 2048)),
            AnalysisViews[3]);
      }
      EXPECT_TRUE(State.PipeResult.MedIRDeferred);
      EXPECT_TRUE(State.PipeResult.MedFuncs.empty());
      EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);
    }
    // The CFG API can be the first analysis request without explicit view
    // preparation. It reads LowIR alone, and a later HighIR view must still
    // finish the analysis and the projection.
    neverd::sdk::SessionTestAccess::selectFunction(State, Entry);
    EXPECT_EQ(takeString(neverd_cfg_json(Session, Entry)), AnalysisViews[2]);
    EXPECT_TRUE(State.PipeResult.MedIRDeferred);
    EXPECT_TRUE(State.PipeResult.PendingCallEffects);
    EXPECT_TRUE(State.PipeResult.CallMayWriteGPRs.empty());
    EXPECT_TRUE(State.PipeResult.MedFuncs.empty());
    EXPECT_TRUE(State.PipeResult.HighFuncs.empty());
    const auto *Low = State.findLowFunc(Entry);
    ASSERT_FALSE(takeString(neverd_ir_high(Session, Entry)).empty());
    EXPECT_FALSE(State.PipeResult.MedIRDeferred);
    EXPECT_FALSE(State.PipeResult.PendingCallEffects);
    EXPECT_FALSE(State.PipeResult.HighIRDeferred);
    EXPECT_FALSE(State.PipeResult.HighFuncs.empty());
    EXPECT_EQ(State.findLowFunc(Entry), Low);
    EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);

    // The graph's own view prepares the same LowIR. Every deeper view of
    // the selection continues that run and reads what a full run gives.
    neverd::sdk::SessionTestAccess::selectFunction(State, Entry);
    ASSERT_EQ(neverd_prepare_function_view(Session, Entry, "cfg"), 1);
    EXPECT_TRUE(State.PipeResult.MedIRDeferred);
    EXPECT_TRUE(State.PipeResult.MedFuncs.empty());
    const auto *Graphed = State.findLowFunc(Entry);
    ASSERT_NE(Graphed, nullptr);
    EXPECT_EQ(takeString(neverd_cfg_json(Session, Entry)), AnalysisViews[2]);
    EXPECT_TRUE(State.PipeResult.MedIRDeferred);
    EXPECT_EQ(analysisViews(), AnalysisViews);
    EXPECT_FALSE(State.PipeResult.MedIRDeferred);
    EXPECT_TRUE(State.PipeResult.HighIRDeferred);
    EXPECT_EQ(State.findLowFunc(Entry), Graphed);
    EXPECT_EQ(takeString(neverd_ir_llvm(Session, Entry)), IR);
    EXPECT_EQ(takeString(neverd_decompile_llvm(Session, Entry)), LLVM);
    EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);
    EXPECT_FALSE(State.PipeResult.HighIRDeferred);
    // A source view straight after the graph's continues it to HighIR too.
    neverd::sdk::SessionTestAccess::selectFunction(State, Entry);
    ASSERT_EQ(neverd_prepare_function_view(Session, Entry, "cfg"), 1);
    EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);
    EXPECT_FALSE(State.PipeResult.MedIRDeferred);
    EXPECT_FALSE(State.PipeResult.HighIRDeferred);
    EXPECT_EQ(analysisViews(), AnalysisViews);
  }
}

TEST_F(SessionCAPITest, FunctionViewRejectsUnknownPreparationWithoutMutation) {
  const auto Path = write("deferred-invalid.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_EQ(neverd_prepare_function_view(Session, Entry, "llvm"), 1);
  const auto *Low = State.findLowFunc(Entry);
  for (const char *View : {static_cast<const char *>(nullptr), "", "unknown"}) {
    EXPECT_EQ(neverd_prepare_function_view(Session, Entry + 0x10, View), 0);
    EXPECT_EQ(State.findLowFunc(Entry), Low);
    EXPECT_TRUE(State.PipeResult.HighIRDeferred);
    EXPECT_EQ(takeString(neverd_last_error(Session)), "invalid function view");
  }
  EXPECT_EQ(neverd_prepare_function_view(nullptr, Entry, "llvm"), 0);
}

TEST_F(SessionCAPITest, SelectedRunsPublishOnlyFunctionsTheListLacks) {
  const auto Path = write("published.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  const auto Listed = [&] {
    std::vector<neverd_va_t> Entries;
    for (int I = 0; I < neverd_func_count(Session); ++I)
      Entries.push_back(neverd_func_entry(Session, I));
    return Entries;
  };
  const auto Before = Listed();
  ASSERT_FALSE(Before.empty());
  ASSERT_TRUE(std::is_sorted(Before.begin(), Before.end()));
  // A run of a listed function leaves the list as it was.
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  EXPECT_EQ(Listed(), Before);
  // A run that lifts an entry the list lacks publishes it, in order.
  ASSERT_EQ(neverd_prepare_function(Session, Entry + 0x20), 1);
  auto With = Before;
  With.insert(std::upper_bound(With.begin(), With.end(), Entry + 0x20),
              Entry + 0x20);
  EXPECT_EQ(Listed(), With);
  // The next selection lists the image's functions again.
  ASSERT_EQ(neverd_prepare_function(Session, Entry + 0x10), 1);
  EXPECT_EQ(Listed(), Before);
}

TEST_F(SessionCAPITest, RecoveredExtentsKeepFunctionNamesAndLaterRenames) {
  const auto Path = write("extent-names.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  for (auto &Symbol : State.Img.Symbols)
    if (Symbol.IsFunc)
      Symbol.Size = 0;
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  const int Count = neverd_func_count(Session);
  for (unsigned Offset : {0u, 0x10u, 0x40u}) {
    const auto Address = Entry + Offset;
    const int Before = neverd_func_find_by_addr(Session, Address);
    ASSERT_GE(Before, 0);
    EXPECT_EQ(neverd_func_size(Session, Before), 0u);
    const auto Name = takeString(neverd_func_name(Session, Before));
    ASSERT_FALSE(Name.empty());
    EXPECT_EQ(neverd_func_entry(
                  Session, neverd_func_find_by_name(Session, Name.c_str())),
              Address);
    ASSERT_EQ(neverd_prepare_function(Session, Address), 1)
        << takeString(neverd_last_error(Session));
    EXPECT_EQ(neverd_func_count(Session), Count);
    const int After = neverd_func_find_by_name(Session, Name.c_str());
    ASSERT_GE(After, 0);
    EXPECT_EQ(neverd_func_entry(Session, After), Address);
    EXPECT_EQ(neverd_func_size(Session, After), 6u);
  }
  const int First = neverd_func_find_by_addr(Session, Entry);
  const auto Former = takeString(neverd_func_name(Session, First));
  ASSERT_EQ(neverd_rename_func(Session, Former.c_str(), "reviewed_extent"), 0);
  EXPECT_EQ(neverd_func_find_by_name(Session, Former.c_str()), First);
  const int Renamed = neverd_func_find_by_name(Session, "reviewed_extent");
  ASSERT_GE(Renamed, 0);
  EXPECT_EQ(neverd_func_entry(Session, Renamed), Entry);
  EXPECT_EQ(neverd_func_size(Session, Renamed), 6u);
}

TEST_F(SessionCAPITest, SelectionsKeepTheFunctionListARebuildWouldMake) {
  using neverd::sdk::SessionTestAccess;
  const auto Path = write("kept-list.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  const auto Select = [&](neverd_va_t Function) {
    ASSERT_EQ(neverd_prepare_function(Session, Function), 1)
        << takeString(neverd_last_error(Session));
    ASSERT_GT(neverd_func_count(Session), 0);
  };
  // The first run takes the signature generation of the load, retiring the
  // pipeline state the list was built beside; the next selection builds it.
  Select(Entry);
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
  Select(Entry + 0x10);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  // Then navigation keeps the list, which is the one a rebuild makes.
  Select(Entry);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
  Select(Entry + 0x10);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));

  // A rename, of a function or of an address, is built into the list again.
  const int Index = neverd_func_find_by_addr(Session, Entry + 0x10);
  ASSERT_GE(Index, 0);
  const auto Name = takeString(neverd_func_name(Session, Index));
  ASSERT_EQ(neverd_rename_func(Session, Name.c_str(), "renamed_by_name"), 0);
  EXPECT_FALSE(SessionTestAccess::keepsFunctionList(State));
  Select(Entry);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
  EXPECT_EQ(takeString(neverd_func_name(Session, Index)), "renamed_by_name");
  ASSERT_EQ(neverd_rename_addr(Session, Entry + 0x30, "renamed_code"), 0);
  ASSERT_EQ(neverd_rename_addr(Session, Entry, "renamed_by_address"), 0);
  EXPECT_FALSE(SessionTestAccess::keepsFunctionList(State));
  Select(Entry + 0x10);
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
  EXPECT_EQ(takeString(neverd_func_name(
                Session, neverd_func_find_by_addr(Session, Entry))),
            "renamed_by_address");
  // A name taken in place, of a function, of an address or given up, leaves
  // the list a rebuild makes: a selection keeps it.
  ASSERT_EQ(neverd_rename_take(Session, Entry + 0x10, "taken_in_place"), 0);
  ASSERT_EQ(neverd_rename_take(Session, Entry + 0x30, "taken_code"), 0);
  ASSERT_EQ(neverd_rename_take(Session, Entry, nullptr), 0);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
  Select(Entry);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_EQ(takeString(neverd_func_name(Session, Index)), "taken_in_place");

  // The detector's entries and the user's function edits.
  ASSERT_GT(neverd_session_discover_functions(Session), 0);
  // Completed discovery reconciles provisional loader guesses immediately;
  // its published list already equals a rebuild from the current evidence.
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
  Select(Entry);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
  ASSERT_EQ(neverd_func_create(Session, Entry + 0x30), 0);
  Select(Entry);
  EXPECT_GE(neverd_func_find_by_addr(Session, Entry + 0x30), 0);
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
  ASSERT_EQ(neverd_func_delete(Session, Entry + 0x30), 0);
  Select(Entry + 0x10);
  EXPECT_LT(neverd_func_find_by_addr(Session, Entry + 0x30), 0);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));

  // A run that publishes a function no table states leaves a list no
  // rebuild makes, and the next selection builds it again.
  Select(Entry + 0x20);
  EXPECT_GE(neverd_func_find_by_addr(Session, Entry + 0x20), 0);
  EXPECT_FALSE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_FALSE(SessionTestAccess::functionListIsRebuilt(State));
  Select(Entry);
  EXPECT_LT(neverd_func_find_by_addr(Session, Entry + 0x20), 0);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));

  // Retiring the pipeline builds it again at the next selection.
  SessionTestAccess::clearFeatures(State);
  Select(Entry + 0x10);
  EXPECT_FALSE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
  Select(Entry);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  // So does a symbol the image gains.
  State.Img.Symbols.push_back(neverd::Symbol::makeFunc(Entry + 0x48, 2));
  EXPECT_FALSE(SessionTestAccess::keepsFunctionList(State));
  Select(Entry + 0x10);
  EXPECT_GE(neverd_func_find_by_addr(Session, Entry + 0x48), 0);
  EXPECT_TRUE(SessionTestAccess::keepsFunctionList(State));
  EXPECT_TRUE(SessionTestAccess::functionListIsRebuilt(State));
}

TEST_F(SessionCAPITest, SessionCReadsTheImageFunctionNamesItsSymbolsHold) {
  using neverd::sdk::SessionTestAccess;
  const auto Path = write("own-names.elf", makeAnalysisCacheELF(false));
  // A function of the image named like a C library routine is the image's
  // own: its caller's C declares it rather than including its header.
  const auto NameCallee = [](neverd_session_t Target, llvm::StringRef Name) {
    auto &State = *neverd::sdk::toSession(Target);
    auto Named =
        neverd::Symbol::makeFunc(neverd_session_entry_addr(Target) + 0x40, 6);
    Named.Name = Name.str();
    Named.Origin = neverd::NameOrigin::Stated;
    State.Img.Symbols.push_back(std::move(Named));
  };
  const auto Fresh = [&](llvm::ArrayRef<llvm::StringRef> Names) {
    neverd_session_t Other = neverd_session_create();
    EXPECT_EQ(neverd_session_load(Other, Path.c_str()), 1);
    const auto Entry = seedAnalysisCacheSymbols(Other);
    for (llvm::StringRef Name : Names)
      NameCallee(Other, Name);
    SessionTestAccess::resetFunctions(*neverd::sdk::toSession(Other));
    auto Text = takeString(neverd_decompile(Other, Entry));
    neverd_session_destroy(Other);
    return Text;
  };
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  const auto Unnamed = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Unnamed.empty()) << takeString(neverd_last_error(Session));
  EXPECT_EQ(Unnamed, Fresh({}));
  // A symbol the image gains is read again at the next emission: the
  // callee it names is the image's own, which no header declares.
  NameCallee(Session, "strlen");
  SessionTestAccess::resetFunctions(State);
  SessionTestAccess::selectFunction(State, Entry);
  const auto Own = takeString(neverd_decompile(Session, Entry));
  // The image's definition has its own C identifier, retaining the raw
  // symbol as a link label without adopting the library's prototype.
  EXPECT_NE(Own.find("strlen_4000B8("), std::string::npos) << Own;
  EXPECT_NE(Own.find("strlen_4000B8("), Own.rfind("strlen_4000B8(")) << Own;
  EXPECT_NE(Own.find("__asm__(\"strlen\")"), std::string::npos) << Own;
  EXPECT_EQ(Own.find("#include <string.h>"), std::string::npos) << Own;
  // Any other change to the symbols goes with retiring the pipeline, which
  // drops the names read before, even when the table keeps its size.
  for (auto &Sym : State.Img.Symbols)
    if (Sym.Name == "strlen")
      Sym.Name = "strcpy";
  SessionTestAccess::clearPipeline(State);
  const auto Renamed = takeString(neverd_decompile(Session, Entry));
  EXPECT_EQ(Renamed, Fresh({"strcpy"}));
  EXPECT_NE(Renamed.find("__asm__(\"strcpy\")"), std::string::npos) << Renamed;
  EXPECT_EQ(Renamed.find("__asm__(\"strlen\")"), std::string::npos) << Renamed;
}

TEST_F(SessionCAPITest, AnalysisCacheSurvivesOnlyFunctionNavigation) {
  const auto Path = write("cache.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  const auto Facts =
      neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache);
  ASSERT_NE(Facts, nullptr);
  const auto Source = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_prepare_function(Session, Entry + 0x10), 1);
  EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
  EXPECT_EQ(State.findLowFunc(Entry), nullptr);
  EXPECT_TRUE(State.FunctionSources.empty());
  EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);
  EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);

  // A failed reload does not replace the image or destroy usable analysis.
  const auto Missing = (Directory / "does-not-exist.elf").string();
  EXPECT_EQ(neverd_session_load(Session, Missing.c_str()), 0);
  EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
  EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);
}

TEST_F(SessionCAPITest, AnalysisCacheRecoversASharedOmittedCalleeOnce) {
  // Two callers call the routine at +0x40, which returns an argument and
  // which neither selection emits.  Their calls take their arguments from the
  // setup the caller writes, so a run recovers that callee's ABI too, on i386
  // in two regparm passes.  The second selection takes the recovery the first
  // kept, and decompiles as a fresh session does.
  struct Case {
    const char *Name;
    std::string Image;
    unsigned CallerBytes, CalleeBytes;
    size_t SecondPasses;
  };
  // AArch64: stp x29, x30, [sp, #-16]!; bl +0x40; ldp x29, x30, [sp], #16;
  // ret, and a callee mov x0, x1; ret.
  std::string AArch64(0x48, '\0');
  const auto Word = [&](size_t At, uint32_t Insn) {
    for (unsigned I = 0; I != 4; ++I)
      AArch64[At + I] = static_cast<char>(Insn >> (I * 8));
  };
  for (const size_t From : {size_t{0}, size_t{0x10}}) {
    Word(From, 0xa9bf7bfd);
    Word(From + 4, 0x94000000 | static_cast<uint32_t>((0x40 - From - 4) >> 2));
    Word(From + 8, 0xa8c17bfd);
    Word(From + 12, 0xd65f03c0);
  }
  Word(0x40, 0xaa0103e0);
  Word(0x44, 0xd65f03c0);
  // i386: push imm8; call +0x40; add esp, 4; ret, and a callee
  // mov eax, [esp+4]; ret.
  std::string I386(0x48, '\xcc');
  for (const size_t From : {size_t{0}, size_t{0x10}}) {
    const uint32_t Rel = static_cast<uint32_t>(0x40 - (From + 7));
    const char Caller[] = {'\x6a',
                           static_cast<char>(5 + From),
                           '\xe8',
                           static_cast<char>(Rel),
                           static_cast<char>(Rel >> 8),
                           static_cast<char>(Rel >> 16),
                           static_cast<char>(Rel >> 24),
                           '\x83',
                           '\xc4',
                           '\x04',
                           '\xc3'};
    I386.replace(From, sizeof(Caller), Caller, sizeof(Caller));
  }
  I386.replace(0x40, 5, "\x8b\x44\x24\x04\xc3", 5);
  const Case Cases[] = {
      {"aarch64.elf", makeNativeELF(true, 0x400000, {}, AArch64), 16, 8, 0},
      {"i386.exe", makePE32(I386, std::string(16, '\0'), {}), 11, 5, 1}};
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.Name);
    const auto Path = write(C.Name, C.Image);
    const auto Seed = [&](neverd_session_t Target) {
      auto &State = *neverd::sdk::toSession(Target);
      const auto Entry = neverd_session_entry_addr(Target);
      for (const auto &[Offset, Size] : {std::pair{0x0u, C.CallerBytes},
                                         {0x10u, C.CallerBytes},
                                         {0x40u, C.CalleeBytes}})
        State.Img.Symbols.push_back(
            neverd::Symbol::makeFunc(Entry + Offset, Size));
      neverd::sdk::SessionTestAccess::resetFunctions(State);
      return Entry;
    };
    neverd_session_t Kept = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Kept, Path.c_str()), 1);
    const auto Entry = Seed(Kept);
    auto &State = *neverd::sdk::toSession(Kept);
    ASSERT_FALSE(takeString(neverd_decompile(Kept, Entry)).empty())
        << takeString(neverd_last_error(Kept));
    const auto *Memo =
        neverd::PipelineTestPeer::calleeSignatures(State.AnalysisCache);
    ASSERT_NE(Memo, nullptr);
    // The recoveries and second passes the memo keeps of the shared callee.
    const auto Recoveries = [&] {
      std::pair<size_t, size_t> Count;
      if (const auto Found = Memo->Callees.find(Entry + 0x40);
          Found != Memo->Callees.end())
        for (const auto &Conversion : Found->second.Conversions)
          for (const auto &Recovery : Conversion.Recoveries) {
            ++Count.first;
            Count.second += Recovery.Seconds.size();
          }
      return Count;
    };
    EXPECT_EQ(Recoveries(), std::make_pair(size_t{1}, C.SecondPasses));
    const auto Second = takeString(neverd_decompile(Kept, Entry + 0x10));
    ASSERT_FALSE(Second.empty()) << takeString(neverd_last_error(Kept));
    EXPECT_EQ(Recoveries(), std::make_pair(size_t{1}, C.SecondPasses));
    neverd_session_destroy(Kept);

    neverd_session_t Fresh = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Fresh, Path.c_str()), 1);
    ASSERT_EQ(Seed(Fresh), Entry);
    EXPECT_EQ(takeString(neverd_decompile(Fresh, Entry + 0x10)), Second);
    neverd_session_destroy(Fresh);
  }
}

TEST_F(SessionCAPITest, AArch64CachedAndUnsizedCalleesShareABatch) {
  // The first caller warms one callee. The second adds an unsized
  // callee, the only cache miss and a zero byte estimate. The third
  // needs both again. Each selection must agree with a cold session.
  std::string Code(0x70, '\0');
  const auto Word = [&](unsigned At, uint32_t Insn) {
    for (unsigned I = 0; I < 4; ++I)
      Code[At + I] = static_cast<char>(Insn >> (I * 8));
  };
  for (unsigned At : {0u, 0x20u, 0x40u}) {
    Word(At, 0xa9bf7bfd); // stp x29, x30, [sp, #-16]!
    Word(At + 4, 0x94000000 | ((0x60 - At - 4) >> 2));
    Word(At + 8, At ? 0x94000000 | ((0x68 - At - 8) >> 2) : 0xd503201f);
    Word(At + 12, 0xa8c17bfd); // ldp x29, x30, [sp], #16
    Word(At + 16, 0xd65f03c0);
  }
  Word(0x60, 0xaa0103e0); // mov x0, x1
  Word(0x64, 0xd65f03c0);
  Word(0x68, 0x91001c00); // add x0, x0, #7
  Word(0x6c, 0xd65f03c0);
  const auto Path = write("batch.elf", makeNativeELF(true, 0x400000, {}, Code));
  const auto Seed = [](neverd_session_t Target) {
    auto &State = *neverd::sdk::toSession(Target);
    const auto Entry = neverd_session_entry_addr(Target);
    for (unsigned Offset : {0u, 0x20u, 0x40u})
      State.Img.Symbols.push_back(neverd::Symbol::makeFunc(Entry + Offset, 20));
    State.Img.Symbols.push_back(neverd::Symbol::makeFunc(Entry + 0x60, 8));
    State.Img.Symbols.push_back(neverd::Symbol::makeFunc(Entry + 0x68, 0));
    neverd::sdk::SessionTestAccess::resetFunctions(State);
    return Entry;
  };
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = Seed(Session);
  ASSERT_FALSE(takeString(neverd_decompile(Session, Entry)).empty());
  for (unsigned Offset : {0x20u, 0x40u}) {
    SCOPED_TRACE(Offset);
    const auto Warm = takeString(neverd_decompile(Session, Entry + Offset));
    ASSERT_FALSE(Warm.empty()) << takeString(neverd_last_error(Session));
    const auto *Memo = neverd::PipelineTestPeer::calleeSignatures(
        neverd::sdk::toSession(Session)->AnalysisCache);
    ASSERT_NE(Memo, nullptr);
    EXPECT_TRUE(Memo->Callees.count(Entry + 0x60));
    EXPECT_TRUE(Memo->Callees.count(Entry + 0x68));

    neverd_session_t Fresh = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Fresh, Path.c_str()), 1);
    ASSERT_EQ(Seed(Fresh), Entry);
    EXPECT_EQ(takeString(neverd_decompile(Fresh, Entry + Offset)), Warm);
    neverd_session_destroy(Fresh);
  }
}

TEST_F(SessionCAPITest, AnalysisCacheSurvivesSelectingAnEntryNoSymbolStarts) {
  const auto Path = write("cache.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  // The padding at Entry + 0x20 starts no symbol.
  for (const auto &Sym : State.Img.Symbols)
    ASSERT_FALSE(Sym.IsFunc && Sym.Addr == Entry + 0x20);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  const auto Facts =
      neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache);
  ASSERT_NE(Facts, nullptr);
  const auto Source = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
  // Its run knows one more entry and keys facts of its own beside these.
  ASSERT_EQ(neverd_prepare_function(Session, Entry + 0x20), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
  EXPECT_FALSE(takeString(neverd_decompile(Session, Entry + 0x10)).empty());
  EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);
  EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
}

TEST_F(SessionCAPITest, AnalysisCacheRetiresOnSameAddressImageReload) {
  const auto First = write("floating.elf", makeAnalysisCacheELF(true));
  const auto Second = write("integer.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, First.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  const auto Facts =
      neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache);
  ASSERT_NE(Facts, nullptr);
  const auto Floating = takeString(neverd_ir_low(Session, Entry));
  ASSERT_EQ(neverd_session_load(Session, Second.c_str()), 1);
  EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            nullptr);
  EXPECT_EQ(seedAnalysisCacheSymbols(Session), Entry);
  ASSERT_EQ(neverd_prepare_function(Session, Entry + 0x10), 1);
  EXPECT_NE(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  const auto Integer = takeString(neverd_ir_low(Session, Entry));
  EXPECT_NE(Integer, Floating);
  neverd::sdk::SessionTestAccess::clearPipeline(State);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  EXPECT_EQ(takeString(neverd_ir_low(Session, Entry)), Integer);
}

TEST_F(SessionCAPITest, AnalysisCacheRetiresOnEditsPolicyAndSignatureMatching) {
  const auto Path = write("cache.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  const auto Source = takeString(neverd_decompile(Session, Entry));
  const auto Rebuild = [&] {
    EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
              nullptr);
    EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Source);
    EXPECT_NE(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
              nullptr);
  };
  ASSERT_EQ(neverd_func_create(Session, Entry + 0x20), 0);
  Rebuild();
  ASSERT_EQ(neverd_func_delete(Session, Entry + 0x20), 0);
  Rebuild();
  neverd_evm_set_strict(Session, 0);
  Rebuild();
  const auto Empty = Directory / "empty-signatures";
  std::filesystem::create_directory(Empty);
  ASSERT_GE(neverd_auto_apply_signatures(Session, Empty.string().c_str()), 0);
  Rebuild();
}

TEST_F(SessionCAPITest, PEAnalysisCacheRetiresOnlyWhenHandlersGrowMetadata) {
  // A PE function's preparation decodes its exception handlers, which can
  // add metadata the analysis facts read.  Moving between functions whose
  // handlers add nothing keeps the facts.  A function whose handler still
  // has undecoded language tables, as a focused load leaves it, retires them
  // when its preparation decodes them.
  const auto Fixture = std::filesystem::path(__FILE__).parent_path() /
                       "safety" / "fixtures" / "binaries" /
                       "safety_cases_pe_x64.exe";
  ASSERT_EQ(neverd_session_load(Session, Fixture.string().c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  std::vector<neverd::va_t> Entries;
  for (const auto &F : State.Img.ExceptionMetadata.Functions)
    if (F.Kind == neverd::RuntimeFunctionKind::Primary &&
        F.CodeRange.isValid() && !F.PersonalityVA && Entries.size() < 3)
      Entries.push_back(F.CodeRange.Begin);
  ASSERT_EQ(Entries.size(), 3u);
  ASSERT_EQ(neverd_prepare_function(Session, Entries[0]), 1);
  // A whole image's load decoded every record: handler discovery can add
  // nothing more, so later preparations skip it.
  EXPECT_TRUE(State.ExceptionHandlersSettled);
  const auto Facts =
      neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache);
  ASSERT_NE(Facts, nullptr);
  const auto Source = takeString(neverd_decompile(Session, Entries[0]));
  ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
  (void)neverd::sdk::SessionTestAccess::referenceImageIndex(State);
  const auto ReferenceFacts = State.ReferenceImage;
  ASSERT_EQ(neverd_prepare_function(Session, Entries[1]), 1);
  EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
  EXPECT_EQ(State.ReferenceImage, ReferenceFacts);
  // A record left to materialize leaves discovery work too.
  neverd::BinaryImage Focused = State.Img;
  Focused.COFFPDataRecords.push_back({0x1000, 0x1010, 0x2000, 0x3000});
  EXPECT_FALSE(neverd::coff_loader::exceptionHandlersSettled(Focused));
  auto *Handled = State.Img.ExceptionMetadata.findFunction(Entries[2]);
  ASSERT_NE(Handled, nullptr);
  Handled->PersonalityVA = Entries[0];
  Handled->LanguageTablesResolved = false;
  EXPECT_FALSE(neverd::coff_loader::exceptionHandlersSettled(State.Img));
  // Only a load leaves records undecoded, and it clears the flag too.
  State.ExceptionHandlersSettled = false;
  ASSERT_EQ(neverd_prepare_function(Session, Entries[2]), 1);
  EXPECT_FALSE(State.ReferenceImage);
  EXPECT_TRUE(State.Img.ExceptionMetadata.findFunction(Entries[2])
                  ->LanguageTablesResolved);
  EXPECT_NE(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
  EXPECT_EQ(takeString(neverd_decompile(Session, Entries[0])), Source);
}

TEST_F(SessionCAPITest, PEWarmingSurvivesFunctionsThatInstallHandlers) {
  // A full PE load decodes every handler's language tables, so preparing a
  // function that installs one adds no metadata and keeps the analysis that
  // warming built.  Its source reads the same as without warming.
  const auto Fixture = std::filesystem::path(__FILE__).parent_path() /
                       "Inputs" / "source-patch" / "native-processes" /
                       "x64-original.exe";
  const auto Handled = [](neverd_session_t Owner) {
    std::vector<neverd::va_t> Entries;
    for (const auto &F :
         neverd::sdk::toSession(Owner)->Img.ExceptionMetadata.Functions)
      if (F.PersonalityVA && F.Kind == neverd::RuntimeFunctionKind::Primary &&
          F.CodeRange.isValid())
        Entries.push_back(F.CodeRange.Begin);
    return Entries;
  };
  std::vector<std::string> Cold;
  {
    neverd_session_t Plain = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Plain, Fixture.string().c_str()), 1);
    for (neverd::va_t Entry : Handled(Plain))
      Cold.push_back(takeString(neverd_decompile(Plain, Entry)));
    neverd_session_destroy(Plain);
  }
  ASSERT_GE(Cold.size(), 2u);

  ASSERT_EQ(neverd_session_load(Session, Fixture.string().c_str()), 1);
  auto &State = *neverd::sdk::toSession(Session);
  auto Page = llvm::json::parse(
      takeString(neverd_warm_functions_json(Session, 0, 4096)));
  ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
  const auto *Result = Page->getAsObject();
  ASSERT_NE(Result, nullptr);
  EXPECT_EQ(Result->getBoolean("available"), true);
  EXPECT_GT(Result->getInteger("prepared").value_or(0), 0);
  const auto Facts =
      neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache);
  ASSERT_NE(Facts, nullptr);
  const auto Entries = Handled(Session);
  ASSERT_EQ(Entries.size(), Cold.size());
  for (size_t I = 0; I < Entries.size(); ++I) {
    ASSERT_EQ(neverd_prepare_function(Session, Entries[I]), 1);
    EXPECT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
              Facts);
    EXPECT_EQ(takeString(neverd_decompile(Session, Entries[I])), Cold[I]);
  }
}

TEST_F(SessionCAPITest, AnalysisCacheChecksFeaturesAfterSelectionClearsResult) {
  const auto Path = write("cache.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  const auto Facts =
      neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache);
  ASSERT_NE(Facts, nullptr);
  neverd::sdk::SessionTestAccess::selectFunction(State, Entry + 0x10);
  ASSERT_FALSE(State.PipeRan);
  ASSERT_EQ(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
  neverd::sdk::SessionTestAccess::clearFeatures(
      State); // A feature-generation change while no result is held.
  ASSERT_EQ(neverd_prepare_function(Session, Entry + 0x10), 1);
  EXPECT_NE(neverd::PipelineTestPeer::analysisFacts(State.AnalysisCache),
            Facts);
  const auto Source = takeString(neverd_decompile(Session, Entry + 0x10));
  ASSERT_FALSE(Source.empty());
  neverd::sdk::SessionTestAccess::clearPipeline(State);
  EXPECT_EQ(takeString(neverd_decompile(Session, Entry + 0x10)), Source);
}

TEST_F(SessionCAPITest, PrepareFunctionKeepsAnalysisWithoutEmittingSource) {
  const auto Path = write(
      "prepare.elf", makeNativeELF(false, 0x400000,
                                   std::string("\xb8\x09\x00\x00\x00\xc3", 6)));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Other = Entry + 6;
  auto &State = *neverd::sdk::toSession(Session);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Entry});
  EXPECT_TRUE(State.FunctionSources.empty());
  EXPECT_FALSE(takeString(neverd_ir_low(Session, Entry)).empty());
  EXPECT_FALSE(takeString(neverd_ir_med(Session, Entry)).empty());
  EXPECT_FALSE(takeString(neverd_cfg_json(Session, Entry)).empty());
  EXPECT_TRUE(State.FunctionSources.empty());

  const std::string Original = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Original.empty()) << takeString(neverd_last_error(Session));
  using Route = neverd::sdk::Session::SourceRoute;
  auto *Kept = State.findFunctionSource(Entry, Route::PlainC);
  ASSERT_NE(Kept, nullptr);
  Kept->Text = "/* already emitted */\n";
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  EXPECT_EQ(takeString(neverd_decompile(Session, Entry)),
            "/* already emitted */\n");

  ASSERT_EQ(neverd_prepare_function(Session, Other), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Other});
  EXPECT_TRUE(State.FunctionSources.empty());
  EXPECT_NE(State.findLowFunc(Other), nullptr);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  EXPECT_TRUE(State.FunctionSources.empty());
  EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Original);

  // A whole-image analysis remains whole; preparing a view must not replace
  // it with a restricted pipeline or discard already computed IR.
  neverd_session_restrict_function(Session, 0);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  ASSERT_TRUE(State.OnlyFunctionEntries.empty());
  const auto *Whole = State.findLowFunc(Entry);
  ASSERT_NE(Whole, nullptr);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
  EXPECT_TRUE(State.OnlyFunctionEntries.empty());
  EXPECT_EQ(State.findLowFunc(Entry), Whole);
  EXPECT_TRUE(State.FunctionSources.empty());
}

TEST_F(SessionCAPITest, ExplicitFunctionRefreshRetiresEmittedViewsOnly) {
  EXPECT_EQ(neverd_forget_function_analysis(nullptr, 0), 0);
  EXPECT_EQ(neverd_forget_function_analysis(Session, 0), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("no binary loaded"),
            std::string::npos);
  for (bool AArch64 : {false, true}) {
    const auto Code = AArch64
                          ? std::string("\x20\x01\x80\x52\xc0\x03\x5f\xd6", 8)
                          : std::string("\xb8\x09\x00\x00\x00\xc3", 6);
    const auto Path = write(AArch64 ? "refresh-a64.elf" : "refresh-x64.elf",
                            makeNativeELF(AArch64, 0x400000, Code));
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const auto Entry = neverd_session_entry_addr(Session);
    const auto Before = takeString(neverd_decompile(Session, Entry));
    ASSERT_FALSE(Before.empty());
    auto &State = *neverd::sdk::toSession(Session);
    const auto Raw = State.Img.Raw;
    const auto Count = neverd_func_count(Session);
    auto *Kept = State.findFunctionSource(
        Entry, neverd::sdk::Session::SourceRoute::PlainC);
    ASSERT_NE(Kept, nullptr);
    Kept->Text = "/* stale test document */\n";
    ASSERT_EQ(neverd_forget_function_analysis(Session, Entry), 1);
    EXPECT_FALSE(State.PipeRan);
    EXPECT_TRUE(State.FunctionSources.empty());
    EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{Entry});
    EXPECT_EQ(neverd_func_count(Session), Count);
    EXPECT_EQ(State.Img.Raw, Raw);
    EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Before);
  }
}

TEST_F(SessionCAPITest, PrepareFunctionRejectsMissingInputAndUnknownARMMode) {
  EXPECT_EQ(neverd_prepare_function(nullptr, 0), 0);
  EXPECT_EQ(neverd_prepare_function(Session, 0), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("no binary loaded"),
            std::string::npos);
  EXPECT_TRUE(neverd::sdk::toSession(Session)->OnlyFunctionEntries.empty());
  const auto Path = write("prepare-mode.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  auto &State = *neverd::sdk::toSession(Session);
  // The SDK must reject unknown instruction state before starting analysis.
  State.Img.Arch = neverd::Arch::ARM;
  State.Img.Mode = neverd::InstructionMode::MixedARMThumb;
  State.Img.ARMModeRequiresLocalEvidence = true;
  EXPECT_EQ(neverd_prepare_function(Session, Entry), 0);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("ARM/Thumb mode"),
            std::string::npos);
  EXPECT_FALSE(State.PipeRan);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_EQ(neverd_prepare_function(Session, Entry), 1)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
  EXPECT_TRUE(State.FunctionSources.empty());
}

TEST_F(SessionCAPITest, PrepareFunctionAcceptsAnEntryAtAddressZero) {
  const auto Path =
      write("prepare-zero.bin", std::string("\xb8\x07\x00\x00\x00\xc3", 6));
  ASSERT_EQ(neverd_session_set_load_options(
                Session, R"({"loader":"binary","processor":"x86_64",)"
                         R"("base":"0x0"})"),
            0);
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_EQ(neverd_prepare_function(Session, 0), 1)
      << takeString(neverd_last_error(Session));
  auto &State = *neverd::sdk::toSession(Session);
  EXPECT_EQ(State.OnlyFunctionEntries, std::set<neverd::va_t>{0});
  EXPECT_NE(State.findLowFunc(0), nullptr);
  EXPECT_TRUE(State.FunctionSources.empty());
}

TEST_F(SessionCAPITest, SymbolicSourceKeepsTheLocalVariadicImportContract) {
  const auto Fixture = std::filesystem::path(__FILE__).parent_path() / "types" /
                       "fixtures" / "local_variadic_import.exe";
  std::ifstream Input(Fixture, std::ios::binary);
  ASSERT_TRUE(Input.good());
  const auto Path =
      write("local-variadic.exe",
            std::string(std::istreambuf_iterator<char>(Input), {}));
  for (const bool EnhancedFirst : {false, true}) {
    ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
    const auto Entry = neverd_session_entry_addr(Session);
    ASSERT_FALSE(
        takeString(neverd_local_types_declare(
                       Session,
                       "unsigned long long KeGetCurrentThread(unsigned long "
                       "long x, ...);",
                       nullptr))
            .empty());
    for (const bool Symbolic : {EnhancedFirst, !EnhancedFirst}) {
      SCOPED_TRACE(Symbolic);
      const auto Text = takeString(
          neverd_ir_view_ex_json(Session, Entry, "c", 0, 256,
                                 Symbolic ? R"({"symbolic":true})" : "{}"));
      auto Page = llvm::json::parse(Text);
      ASSERT_TRUE(bool(Page)) << Text;
      const auto Body = Page->getAsObject()->getString("text");
      ASSERT_TRUE(Body);
      EXPECT_TRUE(Body->contains(
          "KeGetCurrentThread(arg0, (uint64_t)0xB, (uint64_t)0xD)"))
          << Body->str();
    }
  }
}

// Both ordinary source routes already fold (x ^ y) + 2 * (x & y).
// Keep a sum that still exercises the optional symbolic simplifier:
// 2 * (x | y) - (x ^ y) + 7 == x + y + 7 modulo 2^32.
static constexpr std::string_view
    SymbolicSum("\x89\xf8\x09\xf0\x01\xc0\x31\xf7\x29\xf8\x83\xc0\x07\xc3", 14);

TEST_F(SessionCAPITest, SourceOptionsKeepOrdinaryAndEnhancedPagesIndependent) {
  std::string Body(SymbolicSum);
  Body.resize(16, '\x90');
  Body.append("\xb8\x07\x00\x00\x00\xc3", 6);
  const auto Path =
      write("source-options.elf", makeNativeELF(false, 0x400000, {}, Body));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  auto &State = *neverd::sdk::toSession(Session);
  State.Img.Symbols.push_back(
      neverd::Symbol::makeFunc(Entry, SymbolicSum.size()));
  State.Img.Symbols.push_back(neverd::Symbol::makeFunc(Entry + 16, 6));
  neverd::sdk::SessionTestAccess::resetFunctions(State);
  const auto Ordinary = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Ordinary.empty()) << takeString(neverd_last_error(Session));
  const auto Low = takeString(neverd_ir_low(Session, Entry));
  const auto Med = takeString(neverd_ir_med(Session, Entry));
  const auto *PreparedLow = State.PipeResult.LowFuncs.data();
  const auto *PreparedMed = State.PipeResult.MedFuncs.data();
  const auto *PreparedHigh = State.PipeResult.HighFuncs.data();
  ASSERT_EQ(State.EnhancedHighIR, nullptr);
  auto Full = takeView(neverd_ir_view_ex_json(Session, Entry, "c", 0, 2048,
                                              R"({"symbolic":true})"));
  ASSERT_TRUE(Full.getString("text")) << takeString(neverd_last_error(Session));
  ASSERT_TRUE(Full.getBoolean("complete").value_or(false));
  const auto Enhanced = Full.getString("text")->str();
  ASSERT_NE(Full.getArray("rows"), nullptr);
  EXPECT_TRUE(std::any_of(Full.getArray("rows")->begin(),
                          Full.getArray("rows")->end(), [](const auto &Value) {
                            const auto *Row = Value.getAsObject();
                            const auto *Addresses =
                                Row ? Row->getArray("addresses") : nullptr;
                            return Addresses && !Addresses->empty();
                          }));
  EXPECT_NE(Ordinary.find('^'), std::string::npos) << Ordinary;
  EXPECT_EQ(Enhanced.find('^'), std::string::npos) << Enhanced;
  EXPECT_NE(Ordinary, Enhanced);
  ASSERT_NE(State.EnhancedHighIR, nullptr);
  const auto *Variant = State.EnhancedHighIR.get();
  std::string Paged;
  for (size_t Offset = 0;;) {
    const auto Page = takeView(neverd_ir_view_ex_json(
        Session, Entry, "c", Offset, 2, R"({"symbolic":true})"));
    ASSERT_TRUE(Page.getString("text"));
    Paged += Page.getString("text")->str();
    if (Page.getBoolean("complete").value_or(false))
      break;
    ASSERT_TRUE(Page.getInteger("next_offset"));
    ASSERT_GT(*Page.getInteger("next_offset"), Offset);
    Offset = *Page.getInteger("next_offset");
    ASSERT_LT(Offset, 10000u);
  }
  EXPECT_EQ(Paged, Enhanced);
  EXPECT_EQ(State.EnhancedHighIR.get(), Variant);
  EXPECT_EQ(State.PipeResult.LowFuncs.data(), PreparedLow);
  EXPECT_EQ(State.PipeResult.MedFuncs.data(), PreparedMed);
  EXPECT_EQ(State.PipeResult.HighFuncs.data(), PreparedHigh);
  EXPECT_EQ(State.SourceOptions, neverd::SourceViewOptions{});
  EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Ordinary);
  EXPECT_EQ(takeString(neverd_ir_low(Session, Entry)), Low);
  EXPECT_EQ(takeString(neverd_ir_med(Session, Entry)), Med);

  // Selecting another function cannot borrow its predecessor's enhanced IR.
  ASSERT_EQ(neverd_prepare_function(Session, Entry + 16), 1);
  EXPECT_EQ(State.EnhancedHighIR, nullptr);
  const auto Other = takeView(neverd_ir_view_ex_json(
      Session, Entry + 16, "c", 0, 2048, R"({"symbolic":true})"));
  ASSERT_TRUE(Other.getString("text"));
  EXPECT_EQ(Other.getString("text")->find('^'), llvm::StringRef::npos);
  EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Ordinary);
  EXPECT_EQ(State.EnhancedHighIR, nullptr);
}

TEST_F(SessionCAPITest, SourceOptionsDoNotDependOnLLVMViewOrder) {
  const auto Path = write("source-view-order.elf", makeAnalysisCacheELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = seedAnalysisCacheSymbols(Session);
  auto &State = *neverd::sdk::toSession(Session);
  std::string Original, Enhanced, Med;
  for (bool LLVMFirst : {false, true}) {
    SCOPED_TRACE(LLVMFirst);
    neverd::sdk::SessionTestAccess::clearPipeline(State);
    ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
    const auto Before = takeString(neverd_ir_med(Session, Entry));
    if (LLVMFirst) {
      ASSERT_FALSE(takeString(neverd_decompile_llvm(Session, Entry)).empty())
          << takeString(neverd_last_error(Session));
      EXPECT_EQ(takeString(neverd_ir_med(Session, Entry)), Before);
    }
    const auto Plain = takeString(neverd_decompile(Session, Entry));
    const auto Page = takeView(neverd_ir_view_ex_json(
        Session, Entry, "c", 0, 2048, R"({"symbolic":true})"));
    ASSERT_TRUE(Page.getString("text"));
    if (!LLVMFirst) {
      Original = Plain;
      Enhanced = Page.getString("text")->str();
      Med = Before;
    } else {
      EXPECT_EQ(Plain, Original);
      EXPECT_EQ(Page.getString("text"), Enhanced);
      EXPECT_EQ(Before, Med);
    }
  }
}

TEST_F(SessionCAPITest, SourceOptionsValidateBeforeChangingAnalysis) {
  const auto Path = write("source-validation.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Original = takeString(neverd_decompile(Session, Entry));
  auto &State = *neverd::sdk::toSession(Session);
  const auto *Prepared = State.PipeResult.HighFuncs.data();
  for (const char *Bad :
       {"[]", "null", "{", R"({"symbolic":1})", R"({"unknown":true})",
        R"({"llvm_control_flow":1})", R"({"llvm_control_flow":null})",
        R"({"llvm_optimization":"O4"})", R"({"llvm_passes":[]})",
        R"({"llvm_optimization":"custom"})",
        R"({"llvm_optimization":"custom","llvm_passes":["inline"]})",
        R"({"llvm_optimization":"custom","llvm_passes":["dce","dce"]})",
        R"({"llvm_optimization":"custom","llvm_passes":[1]})"}) {
    SCOPED_TRACE(Bad);
    EXPECT_EQ(neverd_ir_view_ex_json(Session, Entry, "llvmc", 0, 10, Bad),
              nullptr);
    EXPECT_FALSE(takeString(neverd_last_error(Session)).empty());
    EXPECT_EQ(State.PipeResult.HighFuncs.data(), Prepared);
    EXPECT_EQ(State.SourceOptions, neverd::SourceViewOptions{});
  }
  EXPECT_EQ(neverd_ir_view_ex_json(Session, Entry, "c", 0, 10,
                                   R"({"llvm_optimization":"O3"})"),
            nullptr);
  EXPECT_EQ(neverd_ir_view_ex_json(Session, Entry, "c", 0, 10,
                                   R"({"llvm_control_flow":true})"),
            nullptr);
  EXPECT_EQ(neverd_ir_view_ex_json(Session, Entry, "low", 0, 10, "{}"),
            nullptr);
  EXPECT_EQ(neverd_ir_view_ex_json(Session, Entry, "c", 0, 0, "{}"), nullptr);
  EXPECT_EQ(neverd_ir_view_ex_json(Session, Entry, "c", 0, 2049, "{}"),
            nullptr);
  EXPECT_EQ(takeString(neverd_decompile(Session, Entry)), Original);
}

TEST_F(SessionCAPITest, CachedSourceCopiesHaveIndependentLifetimes) {
  const auto Path = write("cached-source.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  for (auto Read : {neverd_decompile, neverd_decompile_llvm}) {
    const auto Expected = takeString(Read(Session, Entry));
    ASSERT_FALSE(Expected.empty());
    using OwnedText =
        std::unique_ptr<const char, decltype(&neverd_free_string)>;
    OwnedText First(Read(Session, Entry), neverd_free_string);
    OwnedText Second(Read(Session, Entry), neverd_free_string);
    ASSERT_TRUE(First);
    ASSERT_TRUE(Second);
    ASSERT_NE(First.get(), Second.get());
    EXPECT_EQ(Expected, First.get());
    First.reset();
    EXPECT_EQ(Expected, Second.get());
  }
}

TEST_F(SessionCAPITest, SourceLLVMProfilesKeepTheirOwnModulesAndEmission) {
  const auto Path = write("llvm-options.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Ordinary = takeString(neverd_decompile_llvm(Session, Entry));
  ASSERT_FALSE(Ordinary.empty());
  auto &State = *neverd::sdk::toSession(Session);
  const auto ExplicitDefault = takeView(neverd_ir_view_ex_json(
      Session, Entry, "llvmc", 0, 2048,
      R"({"llvm_optimization":"O2","llvm_control_flow":true})"));
  ASSERT_TRUE(ExplicitDefault.getString("text"));
  EXPECT_EQ(ExplicitDefault.getString("text"), Ordinary);
  ASSERT_EQ(State.FunctionSources.size(), 1u);
  EXPECT_EQ(State.FunctionSources.front().Options.LLVM,
            neverd::SourceViewOptions::LLVMOptimization::O2);
  EXPECT_FALSE(State.FunctionSources.front().Options.Symbolic);
  EXPECT_TRUE(State.FunctionSources.front().Options.RecoverControlFlow);
  for (const char *Options :
       {R"({"llvm_optimization":"O0"})", R"({"llvm_optimization":"O1"})",
        R"({"llvm_optimization":"basic"})", R"({"llvm_optimization":"O3"})",
        R"({"llvm_optimization":"custom","llvm_passes":[]})",
        R"({"llvm_optimization":"custom","llvm_passes":["instcombine","dce"]})",
        R"({"llvm_control_flow":false})",
        R"({"llvm_control_flow":false,"symbolic":true})",
        R"({"symbolic":true})"}) {
    SCOPED_TRACE(Options);
    const auto Page = takeView(
        neverd_ir_view_ex_json(Session, Entry, "llvmc", 0, 2048, Options));
    ASSERT_TRUE(Page.getString("text"))
        << takeString(neverd_last_error(Session));
    EXPECT_TRUE(Page.getBoolean("complete").value_or(false));
    EXPECT_EQ(State.SourceOptions, neverd::SourceViewOptions{});
    EXPECT_EQ(takeString(neverd_decompile_llvm(Session, Entry)), Ordinary);
    // A rendered variant must coexist with the baseline rather than overwrite
    // it.
    EXPECT_GE(State.FunctionSources.size(), 2u);
    EXPECT_NE(State.FunctionSources.front().Options,
              std::next(State.FunctionSources.begin())->Options);
  }
}

TEST_F(SessionCAPITest,
       NativeLLVMInspectionPreservesBranchesAcrossSourceViews) {
  // cmp edi,esi; jbe second; return 1; second: return 2. The LLVM source
  // optimizer can turn this diamond into a select; inspection keeps the CFG.
  const std::string Body("\x39\xf7\x76\x06\xb8\x01\x00\x00\x00\xc3"
                         "\xb8\x02\x00\x00\x00\xc3",
                         16);
  const auto Path =
      write("inspect-branches.elf", makeNativeELF(false, 0x400000, {}, Body));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  auto &State = *neverd::sdk::toSession(Session);
  std::string Inspection, Source;
  for (bool SourceFirst : {false, true}) {
    SCOPED_TRACE(SourceFirst);
    neverd::sdk::SessionTestAccess::clearPipeline(State);
    ASSERT_EQ(neverd_prepare_function(Session, Entry), 1);
    if (SourceFirst)
      EXPECT_EQ(takeString(neverd_decompile_llvm(Session, Entry)), Source);
    const auto IR = takeString(neverd_ir_llvm(Session, Entry));
    ASSERT_FALSE(IR.empty()) << takeString(neverd_last_error(Session));
    EXPECT_NE(IR.find("br i1 "), std::string::npos) << IR;
    EXPECT_EQ(IR.find("select i1 "), std::string::npos) << IR;
    if (!SourceFirst)
      Inspection = IR;
    EXPECT_EQ(IR, Inspection);
    const auto C = takeString(neverd_decompile_llvm(Session, Entry));
    ASSERT_FALSE(C.empty()) << takeString(neverd_last_error(Session));
    if (!SourceFirst)
      Source = C;
    EXPECT_EQ(C, Source);
    for (const char *Options :
         {R"({"llvm_optimization":"O0"})",
          R"({"llvm_optimization":"O3","symbolic":true})"}) {
      const auto Page = takeView(
          neverd_ir_view_ex_json(Session, Entry, "llvmc", 0, 2048, Options));
      ASSERT_TRUE(Page.getString("text"));
      EXPECT_EQ(takeString(neverd_ir_llvm(Session, Entry)), Inspection);
      EXPECT_EQ(takeString(neverd_decompile_llvm(Session, Entry)), Source);
    }
  }
}

TEST_F(SessionCAPITest, LLVMViewShowsTheFunctionInAModuleOfItsOwn) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "builds an x86-64 glibc program";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // _start calls __libc_start_main through the slot its GOT holds, and main
  // reads its strings from .rodata: both through NeverD's image mirrors.
  const std::string Binary =
      buildProgram("llvm-view", "#include <stdio.h>\n"
                                "int main(int argc, char **argv) {\n"
                                "  printf(\"%d\\n\", argc);\n"
                                "  puts(\"after printf\");\n"
                                "  return 0;\n"
                                "}\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const neverd_va_t Start = neverd_session_entry_addr(Session);
  const int MainIndex = neverd_func_find_by_name(Session, "main");
  ASSERT_GE(MainIndex, 0);
  const neverd_va_t Main = neverd_func_entry(Session, MainIndex);
  std::optional<neverd_va_t> Slot;
  auto Slots = llvm::json::parse(takeString(neverd_import_slots_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Slots)) << llvm::toString(Slots.takeError());
  for (const llvm::json::Value &Row : *Slots->getAsArray())
    if (Row.getAsObject()->getString("name") == "__libc_start_main")
      Slot =
          std::stoull(Row.getAsObject()->getString("addr")->str(), nullptr, 16);
  ASSERT_TRUE(Slot);
  const auto Hex = [](uint64_t Address) {
    return "0x" + llvm::utohexstr(Address);
  };

  ASSERT_EQ(neverd_prepare_function_view(Session, Start, "llvm"), 1);
  const std::string IR = takeString(neverd_ir_llvm(Session, Start));
  ASSERT_FALSE(IR.empty()) << takeString(neverd_last_error(Session));
  // A module of its own: it assembles and verifies alone.
  {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    const auto Parsed = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_NE(Parsed, nullptr) << Diagnostic.getLineNo() << ": "
                               << Diagnostic.getMessage().str() << "\n"
                               << IR;
    std::string Problems;
    llvm::raw_string_ostream Verifier(Problems);
    EXPECT_FALSE(llvm::verifyModule(*Parsed, &Verifier)) << Problems << IR;
  }
  EXPECT_NE(IR.find("target triple = \"x86_64"), std::string::npos) << IR;
  // What the function refers to is declared before it; its attribute groups
  // follow it.
  const size_t Defined = IR.find("define ");
  ASSERT_NE(Defined, std::string::npos) << IR;
  EXPECT_LT(IR.find("@main("), Defined) << IR;
  EXPECT_LT(IR.find("@__nd_"), Defined) << IR;
  EXPECT_NE(IR.find("attributes #", Defined), std::string::npos) << IR;
  // The slot __libc_start_main is read from, named as the listing names it,
  // beside the load and in the comment over the GOT's mirror, which says
  // what the mirror stands for.
  EXPECT_NE(IR.find("; " + Hex(*Slot) + " __libc_start_main_ptr\n"),
            std::string::npos)
      << IR;
  const std::string Declared = unwrappedComments(IR.substr(0, Defined));
  EXPECT_NE(Declared.find("NeverD's mirror of the "), std::string::npos) << IR;
  EXPECT_NE(Declared.find(", which hold pointers the loader relocates. An "
                          "offset into it is an image address, 0x"),
            std::string::npos)
      << IR;
  EXPECT_LT(IR.find(" = " + Hex(*Slot) + " __libc_start_main_ptr\n"), Defined)
      << IR;

  const auto Page =
      takeView(neverd_ir_view_json(Session, Start, "llvm", 0, 2048));
  ASSERT_EQ(Page.getString("text"), IR);
  EXPECT_EQ(Page.getString("mapping_status"), "unsupported_representation");
  ASSERT_TRUE(Page.getArray("rows") && Page.getArray("library_regions"));
  EXPECT_TRUE(Page.getArray("rows")->empty());
  EXPECT_EQ(Page.getInteger("byte_offset"), 0);
  EXPECT_EQ(Page.getBoolean("complete"), true);
  // The prelude ends where the function's own lines begin.
  const auto *Prelude = Page.getObject("prelude");
  ASSERT_NE(Prelude, nullptr);
  const auto End = Prelude->getInteger("end_byte");
  ASSERT_TRUE(End && *End > 0 && static_cast<size_t>(*End) < IR.size());
  EXPECT_EQ(IR[*End - 1], '\n');
  EXPECT_EQ(Prelude->getInteger("lines"),
            std::count(IR.begin(), IR.begin() + *End, '\n'));
  const std::string Own = "; Address: " + Hex(Start) + "\n";
  EXPECT_EQ(IR.compare(*End, Own.size(), Own), 0) << IR;
  // The epilogue, after the function's closing brace, holds its attribute
  // groups and metadata.
  const auto *Epilogue = Page.getObject("epilogue");
  ASSERT_NE(Epilogue, nullptr);
  const auto Begin = Epilogue->getInteger("begin_byte");
  ASSERT_TRUE(Begin && *Begin > *End &&
              static_cast<size_t>(*Begin) < IR.size());
  EXPECT_EQ(IR.compare(*Begin - 2, 2, "}\n"), 0) << IR;
  EXPECT_NE(IR.find("attributes #", *Begin), std::string::npos) << IR;
  EXPECT_EQ(Epilogue->getInteger("lines"),
            std::count(IR.begin() + *Begin, IR.end(), '\n'));
  // Each name of a global with an image address, by line: the mirror the
  // load reads stands for the slot, the function for its entry.
  std::vector<std::string> Lines;
  for (llvm::StringRef Rest = IR; !Rest.empty();) {
    auto [Line, Next] = Rest.split('\n');
    Lines.push_back(Line.str());
    Rest = Next;
  }
  const auto *References = Page.getArray("references");
  ASSERT_NE(References, nullptr);
  bool SlotNamed = false, StartNamed = false;
  for (const llvm::json::Value &Value : *References) {
    const auto *Reference = Value.getAsObject();
    ASSERT_NE(Reference, nullptr);
    const auto Line = Reference->getInteger("line");
    const auto Name = Reference->getString("name");
    const auto Address = Reference->getString("address");
    ASSERT_TRUE(Line && Name && Address);
    ASSERT_LT(static_cast<size_t>(*Line), Lines.size());
    EXPECT_NE(Lines[*Line].find(Name->str()), std::string::npos);
    SlotNamed |= Name->starts_with("@__nd_") && *Address == Hex(*Slot) &&
                 Lines[*Line].find(" = load ") != std::string::npos;
    StartNamed |= *Name == "@_start" && *Address == Hex(Start);
  }
  EXPECT_TRUE(SlotNamed) << IR;
  EXPECT_TRUE(StartNamed) << IR;
  // Small pages keep the regions and divide the references by their lines.
  const auto Serialized = [](const llvm::json::Value &Value) {
    std::string Text;
    llvm::raw_string_ostream(Text) << Value;
    return Text;
  };
  std::vector<std::string> Whole, Paged;
  for (const llvm::json::Value &Value : *References)
    Whole.push_back(Serialized(Value));
  std::string Text;
  for (int64_t Offset = 0;;) {
    auto Small =
        takeView(neverd_ir_view_json(Session, Start, "llvm", Offset, 3));
    ASSERT_TRUE(Small.getString("text"));
    EXPECT_EQ(Small.getInteger("byte_offset"),
              static_cast<int64_t>(Text.size()));
    Text += Small.getString("text")->str();
    ASSERT_TRUE(Small.getObject("prelude") && Small.getObject("epilogue"));
    EXPECT_EQ(Small.getObject("prelude")->getInteger("end_byte"), End);
    EXPECT_EQ(Small.getObject("epilogue")->getInteger("begin_byte"), Begin);
    for (const llvm::json::Value &Value : *Small.getArray("references")) {
      const auto Line = Value.getAsObject()->getInteger("line");
      EXPECT_TRUE(Line && *Line >= Offset && *Line < Offset + 3);
      Paged.push_back(Serialized(Value));
    }
    if (Small.getBoolean("complete").value_or(false))
      break;
    ASSERT_EQ(Small.getInteger("next_offset"), Offset + 3);
    Offset += 3;
  }
  EXPECT_EQ(Text, IR);
  EXPECT_EQ(Paged, Whole);
  // A name the user gives the slot reaches the comment.
  ASSERT_EQ(neverd_rename_addr(Session, *Slot, "start_slot"), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_NE(takeString(neverd_ir_llvm(Session, Start))
                .find("; " + Hex(*Slot) + " start_slot\n"),
            std::string::npos);

  // main's strings, as the comments beside their references read them.
  ASSERT_EQ(neverd_prepare_function_view(Session, Main, "llvm"), 1);
  const std::string MainIR = takeString(neverd_ir_llvm(Session, Main));
  EXPECT_NE(MainIR.find("; Address: " + Hex(Main) + "\n"), std::string::npos)
      << MainIR;
  EXPECT_NE(MainIR.find(" \"%d\\n\""), std::string::npos) << MainIR;
  EXPECT_NE(MainIR.find(" \"after printf\""), std::string::npos) << MainIR;
#endif
}

TEST_F(SessionCAPITest, LLVMViewCanSeekAcrossAMultilineInstruction) {
#if !defined(__linux__)
  GTEST_SKIP() << "reads the engine's internal view of an LLVM function";
#else
  // A single switch spans several blocks of the line index. Its successor
  // uses a mirror whose comment moved the whole definition down.
  std::string IR = R"(@__nd_data_4000 = external global i64
define i64 @choose(i32 %key) !neverd.rewrite.source-identity !0 {
  switch i32 %key, label %skip [
)";
  for (size_t I = 0; I < 2 * neverd::sdk::kLLVMViewLineStride; ++I)
    IR += "    i32 " + std::to_string(I) + ", label %read\n";
  IR += R"(  ]
read:
  %v = load i64, ptr @__nd_data_4000
  ret i64 %v
skip:
  ret i64 0
}
!0 = !{i32 1, i64 4096}
)";
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  const auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
  ASSERT_NE(Module, nullptr) << Diagnostic.getMessage().str();
  const auto NoNote = [](neverd::va_t) { return std::string(); };
  const auto View = neverd::sdk::renderLLVMFunctionView(
      *Module->getFunction("choose"), neverd::BinaryImage(), NoNote, NoNote);
  const llvm::StringRef Text(View.Text);
  ASSERT_TRUE(Text.contains("switch i32"));
  ASSERT_GT(View.DefinitionBegin, 0u);
  EXPECT_EQ(View.PreludeLines,
            Text.take_front(View.DefinitionBegin).count('\n'));
  EXPECT_EQ(View.EpilogueLines,
            Text.drop_front(View.DefinitionEnd).count('\n'));
  std::vector<size_t> Starts;
  for (size_t I = 0; I < Text.size(); ++I)
    if (I == 0 || Text[I - 1] == '\n')
      Starts.push_back(I);
  ASSERT_EQ(View.LineCount, Starts.size());
  EXPECT_EQ(View.lineOffset(Starts.size()), Text.size());
  EXPECT_EQ(View.lineOffset(std::numeric_limits<size_t>::max()), Text.size());
  for (size_t I = Starts.size(); I; --I)
    EXPECT_EQ(View.lineOffset(I - 1), Starts[I - 1]);
  ASSERT_FALSE(View.References.empty());
  const auto &Load = View.References.back();
  ASSERT_LT(Load.Line, Starts.size());
  EXPECT_EQ(Load.Address, 0x4000u);
  EXPECT_TRUE(
      Text.drop_front(Starts[Load.Line]).trim().starts_with("%v = load"));
#endif
}

TEST_F(SessionCAPITest, LLVMViewMapsEachSpellingOfAMirrorToItsOwnOffset) {
#if !defined(__linux__)
  GTEST_SKIP() << "reads the engine's internal view of an LLVM function";
#else
  // One mirror at two offsets on one line, and on a call, whose callee the
  // printer spells before its arguments.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  const auto Module = llvm::parseAssemblyString(
      R"(target triple = "x86_64-unknown-linux-gnu"
@__nd_data_4000 = internal global [64 x i8] zeroinitializer
@__nd_codeptr_3000 = external global [32 x i8]
declare i64 @callee(ptr, ptr, ptr)
define i64 @pick(i1 %c) !neverd.rewrite.source-identity !0 {
  %p = select i1 %c, ptr getelementptr (i8, ptr @__nd_data_4000, i64 8), ptr getelementptr (i8, ptr @__nd_data_4000, i64 16)
  %q = load i64, ptr getelementptr (i8, ptr @__nd_codeptr_3000, i64 24)
  %r = call i64 @callee(ptr %p, ptr @__nd_data_4000, ptr getelementptr (i8, ptr @__nd_data_4000, i64 32))
  ret i64 %q
}
!0 = !{i32 1, i64 4096}
)",
      Diagnostic, Context);
  ASSERT_NE(Module, nullptr) << Diagnostic.getMessage().str();
  const neverd::BinaryImage Image;
  const auto View = neverd::sdk::renderLLVMFunctionView(
      *Module->getFunction("pick"), Image,
      [](neverd::va_t) { return std::string(); },
      [](neverd::va_t) { return std::string(); });
  ASSERT_EQ(View.Text.find("; NeverD shows"), std::string::npos) << View.Text;
  std::vector<std::string> Lines;
  for (llvm::StringRef Rest = View.Text; !Rest.empty();) {
    auto [Line, Next] = Rest.split('\n');
    Lines.push_back(Line.str());
    Rest = Next;
  }
  const auto On = [&](llvm::StringRef Start) {
    std::vector<std::pair<std::string, uint64_t>> Found;
    for (const auto &Reference : View.References)
      if (llvm::StringRef(Lines[Reference.Line]).trim().starts_with(Start))
        Found.emplace_back(Reference.Name, Reference.Address);
    return Found;
  };
  using Named = std::vector<std::pair<std::string, uint64_t>>;
  EXPECT_EQ(On("%p = select"),
            (Named{{"@__nd_data_4000", 0x4008}, {"@__nd_data_4000", 0x4010}}))
      << View.Text;
  EXPECT_EQ(On("%q = load"), (Named{{"@__nd_codeptr_3000", 0x3018}}));
  EXPECT_EQ(On("%r = call"),
            (Named{{"@__nd_data_4000", 0x4000}, {"@__nd_data_4000", 0x4020}}));
  EXPECT_EQ(On("define"), (Named{{"@pick", 0x1000}}));
  EXPECT_EQ(On("@__nd_data_4000 ="), (Named{{"@__nd_data_4000", 0x4000}}));
  EXPECT_NE(View.Text.find("@__nd_codeptr_3000, i64 24), align 4 ; 0x3018\n"),
            std::string::npos)
      << View.Text;
  EXPECT_NE(View.Text.find(" ; 0x4008, 0x4010\n"), std::string::npos);
  // Each mirror's declaration goes under a comment that says what it stands
  // for and the offsets this function uses, the bare name as +0.
  const size_t Data = View.Text.find("@__nd_data_4000 = ");
  const size_t Pointers = View.Text.find("@__nd_codeptr_3000 = ");
  ASSERT_TRUE(Data != std::string::npos && Pointers != std::string::npos);
  const std::string Comments = unwrappedComments(View.Text);
  EXPECT_NE(Comments.find("NeverD's mirror of the 64 image bytes at 0x4000. "
                          "An offset into it is an image address, 0x4000 + "
                          "offset. This function uses:"),
            std::string::npos)
      << View.Text;
  EXPECT_NE(View.Text.find(";   +0 = 0x4000\n;   +8 = 0x4008\n;   +16 = "
                           "0x4010\n;   +32 = 0x4020\n@__nd_data_4000 = "),
            std::string::npos)
      << View.Text;
  EXPECT_NE(View.Text.find(";   +24 = 0x3018\n@__nd_codeptr_3000 = "),
            std::string::npos)
      << View.Text;
  // Only the code-pointer mirror holds pointers the loader relocates.
  const size_t Relocates =
      Comments.find("which hold pointers the loader relocates");
  EXPECT_TRUE(Relocates > Comments.find("@__nd_data_4000 = ") &&
              Relocates < Comments.find("@__nd_codeptr_3000 = "))
      << View.Text;
#endif
}

TEST_F(SessionCAPITest, SourcePagesReadTheFunctionsKeptEmission) {
  // A copy: renaming writes its sidecar beside the input.
  const auto Input = Directory / "kept-emission.o";
  std::filesystem::copy_file(std::filesystem::path(NEVERD_LIBRARY_FIXTURE_DIR) /
                                 "accessors-inline.o",
                             Input);
  ASSERT_EQ(neverd_session_load(Session, Input.string().c_str()), 1)
      << takeString(neverd_last_error(Session));
  int Index = neverd_func_find_by_name(Session, "_nd_vector_u32_data_inline");
  if (Index < 0)
    Index = neverd_func_find_by_name(Session, "nd_vector_u32_data_inline");
  ASSERT_GE(Index, 0);
  const auto Entry = neverd_func_entry(Session, Index);
  auto &State = *neverd::sdk::toSession(Session);
  using Route = neverd::sdk::Session::SourceRoute;
  const auto Decompile = [&](bool HighC) {
    return takeString(HighC ? neverd_decompile_image_view(Session, Entry)
                            : neverd_decompile_llvm(Session, Entry));
  };
  std::string HighCText;
  for (const bool HighC : {true, false}) {
    const char *Stage = HighC ? "c" : "llvmc";
    SCOPED_TRACE(Stage);
    const Route Kind = HighC ? Route::ImageViewC : Route::LLVMC;
    const std::string Original = Decompile(HighC);
    ASSERT_FALSE(Original.empty()) << takeString(neverd_last_error(Session));
    if (HighC)
      HighCText = Original;
    // A decompile keeps its text; the first page adds the map pages need.
    auto *Kept = State.findFunctionSource(Entry, Kind);
    ASSERT_NE(Kept, nullptr);
    EXPECT_EQ(Kept->Text, Original);
    EXPECT_FALSE(Kept->Map);
    std::string Assembled;
    std::shared_ptr<const neverd::sdk::SourceFunctionView> Indexed;
    for (size_t Offset = 0;;) {
      auto Page =
          takeView(neverd_ir_view_json(Session, Entry, Stage, Offset, 2));
      ASSERT_TRUE(Page.getString("text"));
      Assembled += Page.getString("text")->str();
      Kept = State.findFunctionSource(Entry, Kind);
      ASSERT_NE(Kept, nullptr);
      ASSERT_NE(Kept->View, nullptr);
      if (Indexed)
        EXPECT_EQ(Kept->View, Indexed);
      else
        Indexed = Kept->View;
      if (Page.getBoolean("complete").value_or(false))
        break;
      ASSERT_TRUE(Page.getInteger("next_offset"));
      Offset = *Page.getInteger("next_offset");
      ASSERT_LT(Offset, 10000u);
    }
    EXPECT_EQ(Assembled, Original);
    Kept = State.findFunctionSource(Entry, Kind);
    ASSERT_NE(Kept, nullptr);
    EXPECT_TRUE(Kept->Map);
    // Later pages and decompiles read the kept text instead of emitting the
    // function again.
    Kept->Text = "/* kept */\n";
    Kept->View.reset();
    EXPECT_EQ(takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 2))
                  .getString("text"),
              "/* kept */\n");
    EXPECT_EQ(Decompile(HighC), "/* kept */\n");
  }
  // The user's names are the emitters' input too (data and labels take them,
  // UserNamesNameDataInSymbolsAndC): naming anything emits the source again.
  const std::string Old = takeString(
      neverd_func_name(Session, neverd_func_find_by_addr(Session, Entry)));
  ASSERT_EQ(neverd_rename_func(Session, Old.c_str(), "kept_accessor"), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(State.FunctionSources.empty());
  EXPECT_EQ(Decompile(true).find("/* kept */"), std::string::npos);
  Decompile(false);
  ASSERT_EQ(neverd_rename_addr(Session, Entry, nullptr), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(State.FunctionSources.empty());
  // A new pipeline emits the source again.
  Decompile(true);
  neverd_session_restrict_function(Session, 0);
  EXPECT_TRUE(State.FunctionSources.empty());
  EXPECT_EQ(Decompile(true), HighCText);
}

TEST_F(SessionCAPITest, CViewIncludesOnlyTheRequestedFunctionsNativeHandlers) {
  const auto Path = write("handlers.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  auto &State = *neverd::sdk::toSession(Session);
  neverd::HighFunc Parent;
  Parent.Entry = Entry;
  Parent.Name = "parent";
  Parent.ReturnType = neverd::NdType::makeVoid();
  neverd::HighStmt Region;
  Region.Kind = neverd::StmtKind::CxxTry;
  Region.EHRange = {Entry, Entry + 6};
  neverd::HighEHClause Catch;
  Catch.Kind = neverd::HighEHClauseKind::CxxCatch;
  Catch.HandlerVA = Entry + 0x100;
  Region.EHClauses.push_back(Catch);
  Parent.Body.push_back(Region);
  Parent.StructuredExceptionRegions = 1;
  neverd::HighFunc Handler;
  Handler.Entry = Catch.HandlerVA;
  Handler.Name = "native_handler";
  Handler.ReturnType = neverd::NdType::makeVoid();
  neverd::HighStmt Return;
  Return.Kind = neverd::StmtKind::Return;
  Handler.Body.push_back(Return);
  auto Unrelated = Handler;
  Unrelated.Entry += 0x100;
  Unrelated.Name = "unrelated_function";
  State.PipeResult.HighFuncs = {Parent, Handler, Unrelated};
  const auto Text = takeString(neverd_decompile(Session, Entry));
  ASSERT_FALSE(Text.empty()) << takeString(neverd_last_error(Session));
  EXPECT_NE(Text.find("native_handler(void)"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("unrelated_function"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("try {"), std::string::npos) << Text;
  EXPECT_EQ(takeView(neverd_ir_view_json(Session, Entry, "c", 0, 2048))
                .getString("text"),
            Text);
}

TEST_F(SessionCAPITest, IRViewRejectsInvalidUTF8Representation) {
  EXPECT_EQ(neverd_ir_view_json(Session, 0, "\xff", 0, 1), nullptr);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("UTF-8"),
            std::string::npos);
  auto Unsupported = takeView(neverd_ir_view_json(Session, 0, "unknown", 0, 1));
  EXPECT_EQ(Unsupported.getString("mapping_status"),
            "unsupported_representation");
  EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
}

TEST_F(SessionCAPITest,
       LibraryIdentityIsSharedAndDoesNotReplaceUserOrLinkageNames) {
  const auto Input = Directory / "library-identity.o";
  std::filesystem::copy_file(std::filesystem::path(NEVERD_LIBRARY_FIXTURE_DIR) /
                                 "accessors-inline.o",
                             Input);
  ASSERT_EQ(neverd_session_load(Session, Input.string().c_str()), 1);
  const auto Pack = (std::filesystem::path(NEVERD_LIBRARY_FEATURE_DIR) /
                     "libcxx-23git-arm64-macos-abi1-alternate-clang22.json")
                        .string();
  ASSERT_GE(neverd_apply_signature_file(Session, Pack.c_str()), 0);
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  const auto Graph = takeView(neverd_callgraph_json(Session));
  const auto *Nodes = Graph.getArray("nodes");
  ASSERT_NE(Nodes, nullptr);
  unsigned Checked = 0;
  std::set<std::string> Displays;
  for (const auto &Node : *Nodes) {
    const auto *N = Node.getAsObject();
    ASSERT_NE(N, nullptr);
    const auto *Identity = N->getObject("identity");
    ASSERT_NE(Identity, nullptr);
    const auto *Annotations = Identity->getArray("library_annotations");
    ASSERT_NE(Annotations, nullptr);
    bool Whole = false;
    for (const auto &A : *Annotations)
      Whole |= A.getAsObject()->getString("scope") == "whole-function";
    if (!Whole)
      continue;
    uint64_t Entry;
    ASSERT_TRUE(N->getString("addr"));
    ASSERT_FALSE(N->getString("addr")->getAsInteger(0, Entry));
    auto Resolved = takeView(neverd_resolve_addr(Session, Entry));
    const std::string Raw = Resolved.getString("name")->str();
    EXPECT_EQ(Resolved.getString("name_origin"), "stated");
    EXPECT_EQ(Resolved.getString("linkage_name"), Raw);
    EXPECT_EQ(Resolved.getString("display_name"), N->getString("display_name"));
    EXPECT_NE(Resolved.getString("display_name")->find("::"),
              llvm::StringRef::npos);
    Displays.insert(Resolved.getString("display_name")->str());
    for (const char *Route : {"c", "llvmc"}) {
      auto Page = takeView(neverd_ir_view_json(Session, Entry, Route, 0, 2048));
      const auto *SourceIdentity = Page.getObject("function_identity");
      ASSERT_NE(SourceIdentity, nullptr);
      EXPECT_EQ(SourceIdentity->getString("display_name"),
                Resolved.getString("display_name"));
      EXPECT_EQ(SourceIdentity->getString("linkage_name"), Raw);
    }
    const auto User = "chosen_" + std::to_string(Checked++);
    ASSERT_EQ(neverd_rename_func(Session, Raw.c_str(), User.c_str()), 0);
    auto Renamed = takeView(neverd_resolve_addr(Session, Entry));
    EXPECT_EQ(Renamed.getString("name"), User);
    EXPECT_EQ(Renamed.getString("display_name"), User);
    EXPECT_EQ(Renamed.getString("linkage_name"), Raw);
    EXPECT_EQ(Renamed.getString("name_origin"), "user");
    EXPECT_FALSE(Renamed.getArray("library_annotations")->empty());
  }
  EXPECT_EQ(Checked, 16u);
  EXPECT_EQ(Displays.size(), Checked);
}

TEST_F(SessionCAPITest, IRViewPreservesEscapedLoaderNames) {
  const std::string Name = std::string("entry_") + '\xff';
  const std::string Expected = "entry_\\xFF";
  const auto Path = write("named.elf", makeNamedNativeELF(Name));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Entry = neverd_session_entry_addr(Session);
  int FunctionIndex = -1;
  const int FunctionCount = neverd_func_count(Session);
  for (int I = 0; I < FunctionCount; ++I)
    if (neverd_func_entry(Session, I) == Entry) {
      FunctionIndex = I;
      break;
    }
  ASSERT_GE(FunctionIndex, 0) << takeString(neverd_last_error(Session));
  ASSERT_EQ(takeString(neverd_func_name(Session, FunctionIndex)), Expected);
  for (const char *Stage : {"low", "med"}) {
    SCOPED_TRACE(Stage);
    const std::string Legacy = takeString(std::strcmp(Stage, "low") == 0
                                              ? neverd_ir_low(Session, Entry)
                                              : neverd_ir_med(Session, Entry));
    const std::string LegacyError = takeString(neverd_last_error(Session));
    ASSERT_FALSE(Legacy.empty()) << ::testing::PrintToString(LegacyError);
    ASSERT_NE(Legacy.find(Expected), std::string::npos)
        << "IR: " << ::testing::PrintToString(Legacy)
        << " error: " << ::testing::PrintToString(LegacyError);
    ASSERT_NE(Legacy.find('\n'), std::string::npos);
    auto First = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 1));
    ASSERT_TRUE(First.getString("text"));
    EXPECT_EQ(First.getString("text"), Legacy.substr(0, Legacy.find('\n') + 1));
    EXPECT_TRUE(llvm::json::isUTF8(*First.getString("text")));
    EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
    auto Next = takeView(neverd_ir_view_json(Session, Entry, Stage, 1, 1));
    ASSERT_TRUE(Next.getString("text"));
    EXPECT_FALSE(Next.getString("text")->empty());
    EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
  }
}

TEST_F(SessionCAPITest, IRViewPreservesMultibyteUTF8AcrossPhysicalPages) {
  const std::string Name = "entry_\xc3\xa9\n\xe4\xb8\xad_\xf0\x9f\x98\x80";
  const auto Path = write("unicode.elf", makeNamedNativeELF(Name));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Entry = neverd_session_entry_addr(Session);
  for (const char *Stage : {"low", "med", "high"}) {
    SCOPED_TRACE(Stage);
    const std::string Legacy = takeString(
        std::strcmp(Stage, "low") == 0   ? neverd_ir_low(Session, Entry)
        : std::strcmp(Stage, "med") == 0 ? neverd_ir_med(Session, Entry)
                                         : neverd_ir_high(Session, Entry));
    ASSERT_NE(Legacy.find(Name), std::string::npos);
    size_t Offset = 0;
    std::string Reassembled;
    for (;;) {
      auto Page =
          takeView(neverd_ir_view_json(Session, Entry, Stage, Offset, 1));
      ASSERT_TRUE(Page.getString("text"));
      EXPECT_TRUE(llvm::json::isUTF8(*Page.getString("text")));
      Reassembled += Page.getString("text")->str();
      const auto *Rows = Page.getArray("rows");
      ASSERT_NE(Rows, nullptr);
      ASSERT_EQ(Rows->size(), 1U);
      ASSERT_NE((*Rows)[0].getAsObject(), nullptr);
      EXPECT_EQ((*Rows)[0].getAsObject()->getInteger("line"), Offset);
      if (Page.getBoolean("complete").value_or(false)) {
        EXPECT_EQ(Page.getInteger("total_lines"), Offset + 1);
        break;
      }
      ASSERT_EQ(Page.getInteger("next_offset"), Offset + 1);
      ASSERT_LT(++Offset, 1000U);
    }
    EXPECT_EQ(Reassembled, Legacy);
    EXPECT_TRUE(takeString(neverd_last_error(Session)).empty());
  }
}

TEST_F(SessionCAPITest, SourcePagesLocateTheFunctionAfterItsPrelude) {
  const auto Path = write("prelude.elf", makeNamedNativeELF("entry_fn"));
  ASSERT_EQ(neverd_session_load(Session, Path.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const auto Entry = neverd_session_entry_addr(Session);
  for (const char *Stage : {"c", "llvmc"}) {
    SCOPED_TRACE(Stage);
    auto Page = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 2048));
    ASSERT_TRUE(Page.getString("text"))
        << takeString(neverd_last_error(Session));
    ASSERT_EQ(Page.getBoolean("complete"), true);
    const std::string Text = Page.getString("text")->str();
    EXPECT_EQ(Text, takeString(std::strcmp(Stage, "c") == 0
                                   ? neverd_decompile(Session, Entry)
                                   : neverd_decompile_llvm(Session, Entry)));
    const auto *Prelude = Page.getObject("prelude");
    ASSERT_NE(Prelude, nullptr) << Text;
    const auto Lines = Prelude->getInteger("lines");
    const auto End = Prelude->getInteger("end_byte");
    ASSERT_TRUE(Lines && End);
    ASSERT_GT(*End, 0);
    ASSERT_LT(static_cast<size_t>(*End), Text.size());
    // The prelude is whole lines: includes and declarations before the
    // definition, which holds the function's name.
    EXPECT_EQ(Text[*End - 1], '\n');
    EXPECT_EQ(std::count(Text.begin(), Text.begin() + *End, '\n'), *Lines);
    EXPECT_NE(Text.substr(0, *End).find("#include"), std::string::npos);
    EXPECT_NE(Text.substr(*End).find("entry_fn"), std::string::npos) << Text;
    if (std::strcmp(Stage, "c") == 0)
      EXPECT_EQ(Text.compare(*End, 18, "/* neverd.entry: 0"), 0) << Text;
  }
}

TEST_F(SessionCAPITest, EveryFunctionOfALazilyBoundProgramShowsAsLLVMC) {
#if !defined(__linux__)
  GTEST_SKIP() << "builds a glibc program";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // printf binds lazily: its PLT entry jumps through a GOT slot the dynamic
  // linker writes, and the first PLT entry through the slot it fills with its
  // resolver.  Every function, stubs and all, is C a compiler accepts: no
  // call goes through a data pointer.
  const std::string Binary =
      buildProgram("lazy", "#include <stdio.h>\n"
                           "int main(int argc, char **argv) {\n"
                           "  printf(\"%d %s\\n\", argc, argv[0]);\n"
                           "  return 0;\n"
                           "}\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int Count = neverd_func_count(Session);
  ASSERT_GT(Count, 0);
  const std::regex DataPointerCall(R"(\(\(void\s*\*\)[^()]*\)\s*\()");
  for (int I = 0; I < Count; ++I) {
    const neverd_va_t Entry = neverd_func_entry(Session, I);
    const std::string LLVMC = takeString(neverd_decompile_llvm(Session, Entry));
    EXPECT_FALSE(LLVMC.empty()) << "0x" << llvm::utohexstr(Entry) << ": "
                                << takeString(neverd_last_error(Session));
    EXPECT_FALSE(std::regex_search(LLVMC, DataPointerCall)) << LLVMC;
  }
#endif
}

TEST_F(SessionCAPITest, TLSDescriptorCallsShowAsCallsThroughTheDescriptor) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "builds an x86-64 ELF shared object";
#else
  ASSERT_FALSE(llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
      << "needs a GNU-style host compiler";
  // Exercise the actual GNU TLS descriptor call without requiring the
  // compiler driver's optional GNU2 C dialect. The descriptor resolver gives
  // the counter's offset from the thread pointer; bump adds its int argument.
  const auto Source = write("tls.s", R"(.text
.globl bump
.type bump,@function
bump:
  pushq %rdi
  leaq counter@TLSDESC(%rip), %rax
  call *counter@TLSCALL(%rax)
  movq %rax, %rdx
  popq %rdi
  movl %fs:(%rdx), %eax
  addl %edi, %eax
  movl %eax, %fs:(%rdx)
  retq
.size bump,.-bump
.section .tbss,"awT",@nobits
.p2align 2
.globl counter
.type counter,@tls_object
counter:
  .zero 4
.size counter,4
.section .note.GNU-stack,"",@progbits
)");
  const std::string Library = (Directory / "libtls.so").string();
  std::string Message;
  ASSERT_EQ(llvm::sys::ExecuteAndWait(NEVERD_RUNTIME_FIXTURE_COMPILER,
                                      {NEVERD_RUNTIME_FIXTURE_COMPILER, "-fPIC",
                                       "-shared", Source, "-o", Library},
                                      std::nullopt, {}, 60, 0, &Message),
            0)
      << Message;
  // Linkers place TLS descriptors in different relocation tables. Renaming
  // the section leaves every relocation and instruction unchanged, and must
  // not turn a descriptor resolver into a direct call to the TLS variable.
  std::ifstream Linked(Library, std::ios::binary);
  ASSERT_TRUE(Linked.good());
  std::string Renamed((std::istreambuf_iterator<char>(Linked)),
                      std::istreambuf_iterator<char>());
  const auto RelocationName = Renamed.find(".rela.dyn");
  ASSERT_NE(RelocationName, std::string::npos);
  Renamed.replace(RelocationName, 9, ".rela.plt");
  const auto PLTLibrary = write("tls-plt.so", Renamed);
  for (const auto &Input : {Library, PLTLibrary}) {
    SCOPED_TRACE(Input);
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
        << takeString(neverd_last_error(Session));
    const int Bump = neverd_func_find_by_name(Session, "bump");
    ASSERT_GE(Bump, 0);
    const std::string LLVMC = takeString(
        neverd_decompile_llvm(Session, neverd_func_entry(Session, Bump)));
    ASSERT_FALSE(LLVMC.empty()) << takeString(neverd_last_error(Session));
    EXPECT_NE(LLVMC.find("(*)("), std::string::npos) << LLVMC;
    EXPECT_EQ(LLVMC.find("counter("), std::string::npos) << LLVMC;
  }
#endif
}

TEST_F(SessionCAPITest, DebugParametersNameTheRegistersTheyArriveIn) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "builds an x86-64 System V program";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // a and b arrive in xmm0 and xmm1 and c, an x87 long double, on the
  // stack: the reads of xmm0 and xmm1 are a and b, as the debug
  // declaration names them, whatever numbering the lift gave them.
  const auto Source =
      write("mix.c", "__attribute__((noinline))\n"
                     "double mix(double a, float b, long double c) {\n"
                     "  return a * 1.5 + b / 3.0 + (double)(c + c);\n"
                     "}\n"
                     "int main(int argc, char **argv) {\n"
                     "  return (int)mix(argc, 2.0f, 3.0L);\n"
                     "}\n");
  const std::string Binary = (Directory / "mix").string();
  std::string Message;
  ASSERT_EQ(
      llvm::sys::ExecuteAndWait(NEVERD_RUNTIME_FIXTURE_COMPILER,
                                {NEVERD_RUNTIME_FIXTURE_COMPILER, "-O2", "-g",
                                 "-fPIE", "-pie", Source, "-o", Binary},
                                std::nullopt, {}, 60, 0, &Message),
      0)
      << Message;
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int Mix = neverd_func_find_by_name(Session, "mix");
  ASSERT_GE(Mix, 0);
  const std::string HighC =
      takeString(neverd_decompile(Session, neverd_func_entry(Session, Mix)));
  ASSERT_FALSE(HighC.empty()) << takeString(neverd_last_error(Session));
  EXPECT_NE(HighC.find("double mix(double a, float b"), std::string::npos)
      << HighC;
  EXPECT_EQ(HighC.find("arg6"), std::string::npos) << HighC;
  EXPECT_EQ(HighC.find("arg7"), std::string::npos) << HighC;
  // The x87 value converts where it is used: no helper function.
  EXPECT_EQ(HighC.find("neverd_x87_value"), std::string::npos) << HighC;
  EXPECT_EQ(HighC.find("neverd_mem_"), std::string::npos) << HighC;
#endif
}

TEST_F(SessionCAPITest, StubsOfVariadicImportsPassTheirArgumentsOn) {
#if !defined(__linux__)
  GTEST_SKIP() << "builds a glibc program";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // Each call reaches its import through a PLT stub, which passes every
  // argument on.  C passes no `...` on, so the stub shows as a function that
  // hands printf's variadic arguments to vprintf, reads open's mode, and
  // collects execl's pointers for execv, in both C backends.
  const std::string Binary =
      buildProgram("variadic", "#include <fcntl.h>\n"
                               "#include <stdio.h>\n"
                               "#include <unistd.h>\n"
                               "int main(int argc, char **argv) {\n"
                               "  printf(\"%d %s\\n\", argc, argv[0]);\n"
                               "  int fd = open(argv[0], O_RDONLY);\n"
                               "  if (argc > 100)\n"
                               "    execl(argv[0], argv[0], (char *)0);\n"
                               "  return fd < 0;\n"
                               "}\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const std::map<std::string, std::string> Forms = {
      {"printf", "vprintf(format, arguments)"},
      {"open", "va_arg(arguments, int)"},
      {"execl", "execv(arg0, (char *const *)vector)"}};
  // PLT veneers have no function symbols. Discover their called entries
  // before enumerating the inventory exposed by the session.
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  std::set<std::string> Shown;
  for (int I = 0; I < neverd_func_count(Session); ++I) {
    const neverd_va_t Entry = neverd_func_entry(Session, I);
    for (const bool LLVM : {false, true}) {
      const std::string Page =
          takeString(LLVM ? neverd_decompile_llvm(Session, Entry)
                          : neverd_decompile(Session, Entry));
      for (const auto &[Import, Form] : Forms) {
        if (Page.find("jumps to the import " + Import + ",") ==
            std::string::npos)
          continue;
        Shown.insert(Import + (LLVM ? " in LLVM-C" : " in HighC"));
        EXPECT_NE(Page.find(Form), std::string::npos) << Page;
        const auto Source = write("stub.c", Page);
        std::string Message;
        EXPECT_EQ(llvm::sys::ExecuteAndWait(
                      NEVERD_RUNTIME_FIXTURE_COMPILER,
                      {NEVERD_RUNTIME_FIXTURE_COMPILER, "-std=gnu11", "-w",
                       "-fno-strict-aliasing", "-c", Source, "-o",
                       (Directory / "stub.o").string()},
                      std::nullopt, {}, 60, 0, &Message),
                  0)
            << Message << Page;
      }
    }
  }
  EXPECT_EQ(Shown.size(), 2 * Forms.size()) << llvm::join(Shown, ", ");
#endif
}

TEST_F(SessionCAPITest, BothCBackendsAgreeWhichFunctionsReturnAValue) {
#if !defined(__linux__)
  GTEST_SKIP() << "builds a glibc program";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // Whether a function returns a value is settled once, on MedIR.  LLVM-C
  // once showed a function that hands back its callee's result as void while
  // its callers used the result.  register_tm_clones, which C declares
  // void, leaves a link-time 0 in RAX where it returns and jumps through a
  // pointer where it does not, and no caller reads a result: both routes
  // show it void.  HighC once showed its branch on the link-time 0.
  const std::string Binary = buildProgram(
      "returns",
      "int g;\n"
      "__attribute__((noinline)) void sink(int x) { g = x; }\n"
      "__attribute__((noinline)) int value(int x) { return x * 3; }\n"
      "__attribute__((noinline)) void tail_void(int x) {\n"
      "  sink(x + 1);\n"
      "}\n"
      "__attribute__((noinline)) int tail_value(int x) {\n"
      "  return value(x + 1);\n"
      "}\n"
      "int main(int argc, char **argv) {\n"
      "  (void)argv;\n"
      "  tail_void(argc);\n"
      "  return tail_value(argc) + g;\n"
      "}\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  const auto ReturnType = [&](const std::string &Page,
                              const std::string &Name) -> std::string {
    std::smatch Match;
    const std::regex Definition("(^|\n)([^ \n][^\n]*?)\\b" + Name +
                                "\\([^\n]*\\) \\{");
    return std::regex_search(Page, Match, Definition)
               ? llvm::StringRef(Match[2].str()).trim().str()
               : "";
  };
  const std::map<std::string, bool> Void = {{"sink", true},
                                            {"tail_void", true},
                                            {"value", false},
                                            {"tail_value", false},
                                            {"register_tm_clones", true}};
  for (const auto &[Name, IsVoid] : Void) {
    SCOPED_TRACE(Name);
    const int Index = neverd_func_find_by_name(Session, Name.c_str());
    ASSERT_GE(Index, 0);
    const neverd_va_t Entry = neverd_func_entry(Session, Index);
    const std::string HighC = takeString(neverd_decompile(Session, Entry));
    const std::string LLVMC = takeString(neverd_decompile_llvm(Session, Entry));
    EXPECT_EQ(ReturnType(HighC, Name) == "void", IsVoid) << HighC;
    EXPECT_EQ(ReturnType(LLVMC, Name) == "void", IsVoid) << LLVMC;
    if (Name == "register_tm_clones") {
      EXPECT_EQ(HighC.find("if ("), std::string::npos) << HighC;
      EXPECT_EQ(LLVMC.find("return 0;"), std::string::npos) << LLVMC;
    }
  }
#endif
}

TEST_F(SessionCAPITest, APLTEntryOfALibrarysOwnVariadicRoutineIsTheRoutine) {
#if !defined(__linux__)
  GTEST_SKIP() << "builds a glibc shared object";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // A shared object calls report, a variadic routine it defines itself,
  // through report's PLT entry, whose slot the loader starts at report.  The
  // entry passes every argument on, which C cannot, so it shows as report;
  // the call through it passes the format and value its caller wrote.  The
  // entry itself is the linker's, which a whole program's unit leaves out.
  const auto Source =
      write("variadic-own.c", "#include <stdarg.h>\n"
                              "#include <stdio.h>\n"
                              "__attribute__((noinline)) void report(const "
                              "char *f, ...) {\n"
                              "  va_list a;\n"
                              "  va_start(a, f);\n"
                              "  vprintf(f, a);\n"
                              "  va_end(a);\n"
                              "}\n"
                              "void use(int x) { report(\"%d\", x); }\n");
  const std::string Library = (Directory / "libreport.so").string();
  std::string Message;
  ASSERT_EQ(
      llvm::sys::ExecuteAndWait(NEVERD_RUNTIME_FIXTURE_COMPILER,
                                {NEVERD_RUNTIME_FIXTURE_COMPILER, "-O1",
                                 "-fPIC", "-shared", Source, "-o", Library},
                                std::nullopt, {}, 60, 0, &Message),
      0)
      << Message;
  const std::string Page = takeString(
      neverd_decompile_all(Session, Library.c_str(), /*UseLlvmRoute=*/0, 0, 0));
  ASSERT_FALSE(Page.empty()) << takeString(neverd_last_error(Session));
  EXPECT_EQ(Page.find("jumps to the import report,"), std::string::npos)
      << Page;
  EXPECT_NE(Page.find("report((int64_t)(uintptr_t)(\"%d\"), "),
            std::string::npos)
      << Page;
  EXPECT_EQ(Page.find("report(0"), std::string::npos) << Page;
#endif
}

TEST_F(SessionCAPITest, StartAloneCallsTheBoundStartupImportWithMain) {
#if !defined(__linux__)
  GTEST_SKIP() << "builds a glibc program";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  const std::string Binary =
      buildProgram("startup", "int main(void) { return 0; }\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int Start = neverd_func_find_by_name(Session, "_start");
  if (Start < 0)
    GTEST_SKIP() << "the start file defines no _start symbol";
  const auto Entry = neverd_func_entry(Session, Start);
  // Only _start is lifted.  It passes main's address to __libc_start_main,
  // which it calls through the GOT slot the loader binds.
  const std::string LLVMC = takeString(neverd_decompile_llvm(Session, Entry));
  ASSERT_FALSE(LLVMC.empty()) << takeString(neverd_last_error(Session));
  EXPECT_NE(LLVMC.find("__libc_start_main("), std::string::npos) << LLVMC;
  // main's address is main, which the image's symbol names, as a call of it
  // does: the image's number for it names nothing once a position-independent
  // image loads elsewhere.
  const int Main = neverd_func_find_by_name(Session, "main");
  ASSERT_GE(Main, 0);
  EXPECT_NE(LLVMC.find("(uintptr_t)((uint64_t)(void*)main), "),
            std::string::npos)
      << LLVMC;
  EXPECT_EQ(LLVMC.find("(uintptr_t)(0x" +
                       llvm::utohexstr(neverd_func_entry(Session, Main)) + ")"),
            std::string::npos)
      << LLVMC;
  const std::string HighC = takeString(neverd_decompile(Session, Entry));
  EXPECT_NE(HighC.find("__libc_start_main("), std::string::npos) << HighC;
#endif
}

TEST_F(SessionCAPITest, SourcePagesNameTheSymbolsOfRenamedFunctions) {
#if !defined(__linux__)
  GTEST_SKIP() << "builds a glibc program";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  const std::string Binary =
      buildProgram("startup_names", "int main(void) { return 0; }\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int Fini = neverd_func_find_by_name(Session, "_fini");
  if (Fini < 0)
    GTEST_SKIP() << "the start files define no _fini symbol";
  const auto Entry = neverd_func_entry(Session, Fini);
  // The C runtime defines _fini itself, so C calls the program's fini: the
  // comment above it and the page name the symbol, which the listing shows.
  for (const char *Stage : {"c", "llvmc"}) {
    SCOPED_TRACE(Stage);
    auto Page = takeView(neverd_ir_view_json(Session, Entry, Stage, 0, 512));
    const auto Text = Page.getString("text");
    ASSERT_TRUE(Text) << takeString(neverd_last_error(Session));
    EXPECT_NE(Text->find("/* _fini */\n"), llvm::StringRef::npos)
        << Text->str();
    const auto *Symbols = Page.getArray("identifier_symbols");
    ASSERT_NE(Symbols, nullptr);
    bool Named = false;
    for (const auto &Value : *Symbols)
      if (const auto *Name = Value.getAsObject();
          Name && Name->getString("identifier") == "fini") {
        EXPECT_EQ(Name->getString("symbol"), "_fini");
        EXPECT_EQ(Name->getString("address"), ("0x" + llvm::utohexstr(Entry)));
        Named = true;
      }
    EXPECT_TRUE(Named) << Text->str();
  }
#endif
}

TEST_F(SessionCAPITest, FunctionsThatShareANameAreNumberedAsIDANumbersThem) {
#if !defined(__linux__)
  GTEST_SKIP() << "builds a glibc program";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // Two files of the program each define a static helper.
  const std::string Binary = buildProgramFrom(
      "shared_names",
      {"__attribute__((noinline)) static int helper(int x) { return x * 3; "
       "}\n"
       "int use_a(int x) { return helper(x); }\n",
       "__attribute__((noinline)) static int helper(int x) { return x - 7; "
       "}\n"
       "int use_b(int x) { return helper(x) * 2; }\n",
       "int use_a(int);\nint use_b(int);\n"
       "int main(int argc, char **argv) {\n"
       "  (void)argv;\n  return use_a(argc) + use_b(argc);\n}\n"});
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const int First = neverd_func_find_by_name(Session, "helper");
  const int Second = neverd_func_find_by_name(Session, "helper_0");
  ASSERT_GE(First, 0);
  ASSERT_GE(Second, 0);
  EXPECT_LT(neverd_func_entry(Session, First),
            neverd_func_entry(Session, Second));
  const neverd_va_t FirstEntry = neverd_func_entry(Session, First);
  const neverd_va_t SecondEntry = neverd_func_entry(Session, Second);
  const std::string FirstQualified =
      "helper_" + llvm::utohexstr(FirstEntry) + "(";
  const std::string SecondQualified =
      "helper_" + llvm::utohexstr(SecondEntry) + "(";
  // Single-function decompilation omits the file-local ELF callees, so both
  // C backends qualify their link names by entry address rather than sharing
  // the ambiguous static spelling or using a listing ordinal.
  for (const auto &[Caller, Expected, Forbidden] :
       {std::tuple{"use_a", FirstQualified, SecondQualified},
        std::tuple{"use_b", SecondQualified, FirstQualified}}) {
    SCOPED_TRACE(Caller);
    const int Index = neverd_func_find_by_name(Session, Caller);
    ASSERT_GE(Index, 0);
    const neverd_va_t Entry = neverd_func_entry(Session, Index);
    for (const std::string &Source :
         {takeString(neverd_decompile(Session, Entry)),
          takeString(neverd_decompile_llvm(Session, Entry))}) {
      ASSERT_FALSE(Source.empty()) << takeString(neverd_last_error(Session));
      EXPECT_NE(Source.find(Expected), std::string::npos) << Source;
      EXPECT_EQ(Source.find(Forbidden), std::string::npos) << Source;
      EXPECT_EQ(Source.find("helper("), std::string::npos) << Source;
    }
  }
  // When both definitions are emitted in the same unit, each caller calls its
  // own file's helper by the numbered name the listing gives it.
  const int UseA = neverd_func_find_by_name(Session, "use_a");
  const int UseB = neverd_func_find_by_name(Session, "use_b");
  ASSERT_GE(UseA, 0);
  ASSERT_GE(UseB, 0);
  const neverd_va_t Selected[] = {FirstEntry, SecondEntry,
                                  neverd_func_entry(Session, UseA),
                                  neverd_func_entry(Session, UseB)};
  const std::string Unit = takeString(neverd_decompile_functions(
      Session, Binary.c_str(), NEVERD_OUTPUT_C, Selected, 4));
  ASSERT_FALSE(Unit.empty()) << takeString(neverd_last_error(Session));
  EXPECT_NE(Unit.find("helper("), std::string::npos) << Unit;
  EXPECT_NE(Unit.find("helper_0("), std::string::npos) << Unit;
#endif
}

TEST_F(SessionCAPITest, AnalyzedLLVMPagesEmitTheirFunctionAlone) {
#if !defined(__linux__)
  GTEST_SKIP() << "builds a glibc program";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // The puts import brings the lazy-binding stub, whose jump through the
  // loader's resolver slot the emitter refuses.
  const std::string Binary = buildProgram(
      "puts", "#include <stdio.h>\nint main(void) { puts(\"neverd\"); }\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1)
      << takeString(neverd_last_error(Session));
  // Analysis covers the whole program, as the workbench's does.
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  const int Start = neverd_func_find_by_name(Session, "_start");
  if (Start < 0)
    GTEST_SKIP() << "the start file defines no _start symbol";
  const auto Entry = neverd_func_entry(Session, Start);
  // A page emits its own function; a refused sibling cannot hide it.
  const std::string LLVMC = takeString(neverd_decompile_llvm(Session, Entry));
  ASSERT_FALSE(LLVMC.empty()) << takeString(neverd_last_error(Session));
  EXPECT_NE(LLVMC.find("__libc_start_main("), std::string::npos) << LLVMC;
  const int Main = neverd_func_find_by_name(Session, "main");
  ASSERT_GE(Main, 0);
  EXPECT_NE(LLVMC.find("(uintptr_t)((uint64_t)(void*)main), "),
            std::string::npos)
      << LLVMC;
  const std::string IR = takeString(neverd_ir_llvm(Session, Entry));
  ASSERT_FALSE(IR.empty()) << takeString(neverd_last_error(Session));
  EXPECT_NE(IR.find("define "), std::string::npos) << IR;
#endif
}

TEST_F(SessionCAPITest, UserFunctionEditsShapeTheListAnalysisAndSidecar) {
  // The second routine is unreachable: only a user's edit makes it a
  // function.
  const auto Input = write(
      "edits.elf", makeNativeELF(false, 0x400000,
                                 std::string_view("\xb8\x09\0\0\0\xc3", 6)));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Second = Entry + 6;
  const std::string EntryHex = "0x" + llvm::utohexstr(Entry);
  const std::string SecondHex = "0x" + llvm::utohexstr(Second);
  ASSERT_GE(neverd_func_find_by_addr(Session, Entry), 0);
  ASSERT_LT(neverd_func_find_by_addr(Session, Second), 0);

  // A function starts in executable code where none does yet.
  EXPECT_EQ(neverd_func_create(Session, 0x10), -1);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("executable"),
            std::string::npos);
  EXPECT_EQ(neverd_func_create(Session, Entry), -1);
  ASSERT_EQ(neverd_func_create(Session, Second), 0)
      << takeString(neverd_last_error(Session));
  const int Created = neverd_func_find_by_addr(Session, Second);
  ASSERT_GE(Created, 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, Created)),
            "sub_" + llvm::utohexstr(Second));
  EXPECT_NE(takeString(neverd_decompile(Session, Second)).find("9"),
            std::string::npos)
      << takeString(neverd_last_error(Session));
  // Whole-program analysis keeps it; as the workbench does, it first lifts
  // the restriction the decompilation left.
  const auto analyzeAll = [&] {
    neverd_session_restrict_function(Session, 0);
    return neverd_session_analyze(Session);
  };
  ASSERT_EQ(analyzeAll(), 1);
  EXPECT_GE(neverd_func_find_by_addr(Session, Second), 0);

  // Saved, the edit comes back with the input.
  EXPECT_EQ(takeString(neverd_functions_json(Session)),
            "[{\"addr\":\"" + SecondHex + "\",\"state\":\"created\"}]");
  ASSERT_EQ(neverd_functions_save(Session), 0)
      << takeString(neverd_last_error(Session));
  {
    neverd_session_t Reopened = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Reopened, Input.c_str()), 1);
    EXPECT_GE(neverd_func_find_by_addr(Reopened, Second), 0);
    neverd_session_destroy(Reopened);
  }

  // A deleted function stays deleted through analysis.  The last edit at an
  // address decides, and a function made again keeps its own name.
  const std::string EntryName = takeString(
      neverd_func_name(Session, neverd_func_find_by_addr(Session, Entry)));
  ASSERT_EQ(neverd_func_delete(Session, Entry), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_LT(neverd_func_find_by_addr(Session, Entry), 0);
  ASSERT_EQ(analyzeAll(), 1);
  EXPECT_LT(neverd_func_find_by_addr(Session, Entry), 0);
  EXPECT_EQ(neverd_func_delete(Session, Entry), -1);
  ASSERT_EQ(neverd_func_delete(Session, Second), 0);
  EXPECT_LT(neverd_func_find_by_addr(Session, Second), 0);
  ASSERT_EQ(neverd_func_create(Session, Entry), 0);
  EXPECT_EQ(takeString(neverd_functions_json(Session)),
            "[{\"addr\":\"" + EntryHex +
                "\",\"state\":\"created\"},{\"addr\":\"" + SecondHex +
                "\",\"state\":\"deleted\"}]");
  // An entry's edit, or a span's, reads alone, as the list says it.
  const auto range = [&](neverd_va_t Begin, neverd_va_t End) {
    return takeString(neverd_functions_range_json(Session, Begin, End));
  };
  EXPECT_EQ(range(Entry, Entry + 1),
            "[{\"addr\":\"" + EntryHex + "\",\"state\":\"created\"}]");
  EXPECT_EQ(range(Second, Second + 1),
            "[{\"addr\":\"" + SecondHex + "\",\"state\":\"deleted\"}]");
  EXPECT_EQ(range(Entry + 1, Second), "[]");
  EXPECT_EQ(range(Entry, Second + 1),
            takeString(neverd_functions_json(Session)));
  EXPECT_EQ(range(Second, Entry), "[]");
  ASSERT_EQ(analyzeAll(), 1);
  const int Restored = neverd_func_find_by_addr(Session, Entry);
  ASSERT_GE(Restored, 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, Restored)), EntryName);
  EXPECT_LT(neverd_func_find_by_addr(Session, Second), 0);
}

TEST_F(SessionCAPITest, UserFunctionAttributesDecideHowCallsEndAndPersist) {
  // entry: call helper; mov eax, 7; ret.  helper: xor eax, eax; ret.
  const auto Input =
      write("attributes.elf",
            makeNativeELF(false, 0x400000, {},
                          std::string_view("\xe8\x06\0\0\0\xb8\x07\0\0\0\xc3"
                                           "\x31\xc0\xc3",
                                           14)));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Helper = Entry + 11;
  const std::string HelperHex = "0x" + llvm::utohexstr(Helper);
  // No symbol names the helper, but discovery finds it: the entry calls it.
  ASSERT_GE(neverd_func_find_by_addr(Session, Helper), 0);
  const auto analyzeAll = [&](neverd_session_t In) {
    neverd_session_restrict_function(In, 0);
    return neverd_session_analyze(In);
  };
  const auto entryReturnsSeven = [&](neverd_session_t In) {
    EXPECT_EQ(analyzeAll(In), 1) << takeString(neverd_last_error(In));
    const std::string Code = takeString(neverd_decompile(In, Entry));
    EXPECT_FALSE(Code.empty()) << takeString(neverd_last_error(In));
    return Code.find("return 7;") != std::string::npos;
  };
  const auto attributes = [&](neverd_session_t In) {
    auto Parsed =
        llvm::json::parse(takeString(neverd_func_attributes_json(In, Helper)));
    EXPECT_TRUE(static_cast<bool>(Parsed)) << takeString(neverd_last_error(In));
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      return llvm::json::Object();
    }
    return *Parsed->getAsObject();
  };
  const auto stated = [&](neverd_session_t In) {
    const llvm::json::Object Row = attributes(In);
    const auto *Stated = Row.getObject("stated");
    return Stated ? std::string(llvm::formatv(
                        "{0}", llvm::json::Value(llvm::json::Object(*Stated))))
                  : std::string();
  };
  const auto lastError = [&] { return takeString(neverd_last_error(Session)); };

  // What the dialog shows: analysis' answers, none stated.
  EXPECT_TRUE(entryReturnsSeven(Session));
  {
    const llvm::json::Object Row = attributes(Session);
    EXPECT_EQ(Row.getString("start"), HelperHex);
    EXPECT_EQ(Row.getString("name"), "sub_" + llvm::utohexstr(Helper));
    EXPECT_EQ(Row.getBoolean("noreturn"), false);
    EXPECT_EQ(Row.getBoolean("library"), false);
    EXPECT_EQ(Row.getInteger("purged_bytes"), 0);
    EXPECT_EQ(Row.get("static")->kind(), llvm::json::Value::Null);
    EXPECT_EQ(Row.get("color")->kind(), llvm::json::Value::Null);
  }
  EXPECT_EQ(stated(Session), "{}");
  EXPECT_EQ(neverd_func_attributes_json(Session, Entry + 5), nullptr);
  EXPECT_NE(lastError().find("no function starts at"), std::string::npos);

  // Stated never to return, a call to it ends its block, as in IDA, in the
  // session's analysis and in a whole program decompiled from its input.
  ASSERT_EQ(neverd_func_edit(Session, Helper, "{\"noreturn\":true}"), 0)
      << lastError();
  EXPECT_FALSE(entryReturnsSeven(Session));
  {
    const std::string Program = takeString(
        neverd_decompile_all(Session, Input.c_str(), /*UseLlvmRoute=*/0,
                             /*NoOpt=*/0, /*MaxFunctions=*/0));
    ASSERT_NE(Program.find("sub_" + llvm::utohexstr(Helper)), std::string::npos)
        << lastError();
    EXPECT_EQ(Program.find("return 7;"), std::string::npos) << Program;
  }
  EXPECT_EQ(attributes(Session).getBoolean("noreturn"), true);
  EXPECT_EQ(stated(Session), "{\"noreturn\":true}");

  // The notes analysis does not read; a key or value no table names is
  // refused and changes nothing.
  ASSERT_EQ(neverd_func_edit(Session, Helper,
                             "{\"library\":true,\"static\":false,"
                             "\"color\":\"#20A0ff\"}"),
            0)
      << lastError();
  const std::string Rows =
      "[{\"addr\":\"" + HelperHex +
      "\",\"color\":\"#20A0FF\",\"library\":true,\"noreturn\":true,"
      "\"static\":false}]";
  EXPECT_EQ(takeString(neverd_functions_json(Session)), Rows);
  // What is stated of a function alone reads at its entry too.
  EXPECT_EQ(
      takeString(neverd_functions_range_json(Session, Helper, Helper + 1)),
      Rows);
  EXPECT_EQ(takeString(neverd_functions_range_json(Session, Entry, Helper)),
            "[]");
  EXPECT_EQ(neverd_func_edit(Session, Helper, "{\"noreturn\":\"yes\"}"), -1);
  EXPECT_NE(lastError().find("\"noreturn\" is true, false or null"),
            std::string::npos);
  EXPECT_EQ(neverd_func_edit(Session, Helper, "{\"colour\":\"#000000\"}"), -1);
  EXPECT_NE(lastError().find("unknown function attribute \"colour\""),
            std::string::npos);
  EXPECT_EQ(neverd_func_edit(Session, Helper, "{\"color\":\"red\"}"), -1);
  EXPECT_EQ(neverd_func_edit(Session, Helper, "[]"), -1);
  EXPECT_EQ(neverd_func_edit(Session, Entry + 5, "{\"library\":true}"), -1);
  EXPECT_NE(lastError().find("no function starts at"), std::string::npos);
  EXPECT_EQ(takeString(neverd_functions_json(Session)), Rows);

  // Saved, the statements come back with the input and decide again.
  ASSERT_EQ(neverd_functions_save(Session), 0) << lastError();
  {
    neverd_session_t Reopened = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Reopened, Input.c_str()), 1);
    EXPECT_FALSE(entryReturnsSeven(Reopened));
    EXPECT_EQ(attributes(Reopened).getString("color"), "#20A0FF");
    neverd_session_destroy(Reopened);
  }

  // Null hands an attribute back to analysis.
  ASSERT_EQ(neverd_func_edit(Session, Helper, "{\"noreturn\":null}"), 0)
      << lastError();
  EXPECT_TRUE(entryReturnsSeven(Session));
  EXPECT_EQ(attributes(Session).getBoolean("noreturn"), false);

  // The statements go with a deleted function; one made again states anew,
  // and its row holds both edits.
  ASSERT_EQ(neverd_func_delete(Session, Helper), 0) << lastError();
  EXPECT_EQ(takeString(neverd_functions_json(Session)),
            "[{\"addr\":\"" + HelperHex + "\",\"state\":\"deleted\"}]");
  ASSERT_EQ(neverd_func_create(Session, Helper), 0) << lastError();
  ASSERT_EQ(neverd_func_edit(Session, Helper, "{\"noreturn\":true}"), 0)
      << lastError();
  EXPECT_EQ(takeString(neverd_functions_json(Session)),
            "[{\"addr\":\"" + HelperHex +
                "\",\"noreturn\":true,\"state\":\"created\"}]");
  ASSERT_EQ(neverd_functions_save(Session), 0) << lastError();
  {
    neverd_session_t Reopened = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Reopened, Input.c_str()), 1);
    EXPECT_FALSE(entryReturnsSeven(Reopened));
    EXPECT_EQ(stated(Reopened), "{\"noreturn\":true}");
    neverd_session_destroy(Reopened);
  }
}

TEST_F(SessionCAPITest, WholeProgramSourceSimplifiesSymbolicallyOnRequest) {
  const auto Input =
      write("mba.elf", makeNativeELF(false, 0x400000, {}, SymbolicSum));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto keepsMBA = [&](int UseLlvmRoute) {
    const std::string Program =
        takeString(neverd_decompile_all(Session, Input.c_str(), UseLlvmRoute,
                                        /*NoOpt=*/0, /*MaxFunctions=*/0));
    EXPECT_NE(Program.find(" + "), std::string::npos)
        << takeString(neverd_last_error(Session)) << Program;
    return Program.find(" ^ ") != std::string::npos ||
           Program.find(" & ") != std::string::npos;
  };
  // Ordinary source keeps the machine's expression in both routes.
  EXPECT_TRUE(keepsMBA(0));
  EXPECT_TRUE(keepsMBA(1));
  neverd_session_set_source_symbolic(Session, 1);
  EXPECT_FALSE(keepsMBA(0));
  EXPECT_FALSE(keepsMBA(1));
  // The choice holds until the caller changes it.
  neverd_session_set_source_symbolic(Session, 0);
  EXPECT_TRUE(keepsMBA(0));
  EXPECT_TRUE(keepsMBA(1));
}

TEST_F(SessionCAPITest, AStatedNoReturnCalleeKeepsItsArguments) {
  // A statement decides whether a call returns, never what its callee reads:
  // one function's C still passes argc, as a whole program's does.
  const std::string Binary =
      buildProgram("stated-noreturn",
                   "#include <stdio.h>\n"
                   "__attribute__((noinline)) void stop(int c) { if (c > 100) "
                   "puts(\"big\"); }\n"
                   "int main(int argc, char **argv) { (void)argv; stop(argc); "
                   "return 7; }\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1);
#if defined(__APPLE__)
  // The host linker exports C symbols with Mach-O's leading underscore.
  // Give the two functions the source names used by the assertions below;
  // the annotation contract is independent of linker spelling.
  const int Stop = neverd_func_find_by_name(Session, "_stop");
  const int Main = neverd_func_find_by_name(Session, "_main");
#else
  const int Stop = neverd_func_find_by_name(Session, "stop");
  const int Main = neverd_func_find_by_name(Session, "main");
#endif
  ASSERT_GE(Stop, 0);
  ASSERT_GE(Main, 0);
#if defined(__APPLE__)
  ASSERT_EQ(
      neverd_rename_addr(Session, neverd_func_entry(Session, Stop), "stop"), 0);
  ASSERT_EQ(
      neverd_rename_addr(Session, neverd_func_entry(Session, Main), "main"), 0);
#endif
  const auto Entry = neverd_func_entry(Session, Main);
  ASSERT_EQ(neverd_func_edit(Session, neverd_func_entry(Session, Stop),
                             "{\"noreturn\":true}"),
            0)
      << takeString(neverd_last_error(Session));
  const std::string One = takeString(neverd_decompile(Session, Entry));
  // main is declared as the C runtime calls it; its argc still reaches the
  // callee rather than being lost with the no-return annotation.
  EXPECT_NE(One.find("main(int32_t argc, char** argv, char** envp)"),
            std::string::npos)
      << One;
  EXPECT_NE(One.find("stop(argc);"), std::string::npos) << One;
  EXPECT_EQ(One.find("return 7;"), std::string::npos) << One;
  neverd_session_restrict_function(Session, 0);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  const std::string Whole = takeString(neverd_decompile(Session, Entry));
  EXPECT_NE(Whole.find("stop(argc);"), std::string::npos) << Whole;
  EXPECT_EQ(Whole.find("return 7;"), std::string::npos) << Whole;
}

TEST_F(SessionCAPITest, AStatedNoReturnReachesTheCallersOfItsCallers) {
  // As IDA passes an edited flag on: once die is stated never to return,
  // fail, which calls it and keeps a return after the call, and leap, which
  // ends in its call or jumps to it, never return either.  One function's C
  // of main ends at fail as the whole program's does, and analysis answers
  // for both what the dialog shows.
  const std::string Binary = buildProgram(
      "stated-noreturn-callers",
      "#include <stdio.h>\n"
      "#include <stdlib.h>\n"
      "static void (*volatile sink)(int) = exit;\n"
      "__attribute__((noinline)) void die(int c) { sink(c); }\n"
      "__attribute__((noinline)) int fail(int c) { die(c); return 42; }\n"
      "__attribute__((noinline)) void leap(int c) { die(c + 1); }\n"
      "int main(int argc, char **argv) {\n"
      "  (void)argv;\n"
      "  if (argc > 5)\n"
      "    leap(argc);\n"
      "  printf(\"%d\\n\", fail(argc));\n"
      "  puts(\"after\");\n"
      "  return 7;\n"
      "}\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1);
#if defined(__APPLE__)
  const std::string Prefix = "_";
#else
  const std::string Prefix;
#endif
  const auto entryOf = [&](const char *Name) {
    const int Index =
        neverd_func_find_by_name(Session, (Prefix + Name).c_str());
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? neverd_va_t(0) : neverd_func_entry(Session, Index);
  };
  const auto Die = entryOf("die"), Fail = entryOf("fail"),
             Leap = entryOf("leap"), Main = entryOf("main");
  ASSERT_NE(Main, 0u);
  const auto analysisSays = [&](neverd_va_t Entry) {
    auto Row = llvm::json::parse(
        takeString(neverd_func_attributes_json(Session, Entry)));
    if (!Row) {
      ADD_FAILURE() << llvm::toString(Row.takeError());
      return false;
    }
    const auto *Object = Row->getAsObject();
    EXPECT_EQ(Object->getObject("stated")->size(), 0u);
    return Object->getBoolean("noreturn").value_or(false);
  };
  EXPECT_FALSE(analysisSays(Fail));
  EXPECT_FALSE(analysisSays(Leap));
  const std::string Before = takeString(neverd_decompile(Session, Main));
  EXPECT_NE(Before.find("return 7;"), std::string::npos) << Before;

  ASSERT_EQ(neverd_func_edit(Session, Die, "{\"noreturn\":true}"), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(analysisSays(Fail));
  EXPECT_TRUE(analysisSays(Leap));
  const std::string One = takeString(neverd_decompile(Session, Main));
  EXPECT_NE(One.find("fail("), std::string::npos) << One;
  EXPECT_EQ(One.find("\"after\""), std::string::npos) << One;
  EXPECT_EQ(One.find("return 7;"), std::string::npos) << One;
  neverd_session_restrict_function(Session, 0);
  ASSERT_EQ(neverd_session_analyze(Session), 1);
  const std::string Whole = takeString(neverd_decompile(Session, Main));
  EXPECT_EQ(Whole.find("\"after\""), std::string::npos) << Whole;
  EXPECT_EQ(Whole.find("return 7;"), std::string::npos) << Whole;
}

TEST_F(SessionCAPITest, ANameLeadsToOneAddress) {
  // The naming rules every front end keeps: an automatic form, or a name
  // another address's function or symbol has, is refused; the address's own
  // name, an empty one and an import's (a local copy may take it, as the
  // safety tests' sinks do) pass, and a symbol the user named otherwise
  // leaves its name free.
  const std::string Binary = buildProgram(
      "names", "#include <stdio.h>\n"
               "int counter;\n"
               "__attribute__((noinline)) int bump(int v) { counter += v; "
               "return counter; }\n"
               "int main(int argc, char **argv) { (void)argv; puts(\"x\"); "
               "return bump(argc); }\n");
  ASSERT_FALSE(Binary.empty());
  ASSERT_EQ(neverd_session_load(Session, Binary.c_str()), 1);
#if defined(__APPLE__)
  const std::string Prefix = "_";
#else
  const std::string Prefix;
#endif
  const auto named = [&](const char *Name) { return Prefix + Name; };
  const auto entryOf = [&](const char *Name) {
    const int Index = neverd_func_find_by_name(Session, named(Name).c_str());
    EXPECT_GE(Index, 0) << Name;
    return Index < 0 ? neverd_va_t(0) : neverd_func_entry(Session, Index);
  };
  const auto Bump = entryOf("bump"), Main = entryOf("main");
  ASSERT_NE(Bump, 0u);
  const auto refused = [&](int Result, const char *Why) {
    const std::string Error = takeString(neverd_last_error(Session));
    return Result == -1 && Error.find(Why) != std::string::npos;
  };

  EXPECT_TRUE(refused(neverd_name_check(Session, Bump, "sub_1234"),
                      "is an automatic name"));
  EXPECT_TRUE(refused(neverd_name_check(Session, Bump, "qword_4010"),
                      "is an automatic name"));
  EXPECT_TRUE(
      refused(neverd_name_check(Session, Bump, "two words"), "no spaces"));
  EXPECT_TRUE(refused(neverd_rename_addr(Session, Bump, named("main").c_str()),
                      "is used at"));
  EXPECT_TRUE(
      refused(neverd_name_check(Session, Bump, named("counter").c_str()),
              "is used at"));
#if defined(__linux__)
  EXPECT_EQ(neverd_name_check(Session, Bump, "puts"), 0)
      << takeString(neverd_last_error(Session));
#endif
  EXPECT_EQ(neverd_name_check(Session, Bump, named("bump").c_str()), 0);
  EXPECT_EQ(neverd_name_check(Session, Bump, ""), 0);

  // Renamed, main's symbol no longer names its address, and its name is
  // free for another function; neverd_rename_func keeps the same rules.
  ASSERT_EQ(neverd_rename_addr(Session, Main, "entry_main"), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(neverd_rename_addr(Session, Bump, named("main").c_str()), 0)
      << takeString(neverd_last_error(Session));
  EXPECT_TRUE(refused(neverd_rename_func(Session, "entry_main", "sub_10"),
                      "is an automatic name"));
  EXPECT_TRUE(
      refused(neverd_rename_func(Session, "entry_main", named("main").c_str()),
              "is used at"));
}

TEST_F(SessionCAPITest, UserDataItemsDefineBytesAndPersist) {
  // After the entry routine: "hello", then a word, in the image's one
  // segment.
  const auto Input = write(
      "items.elf", makeNativeELF(false, 0x400000,
                                 std::string_view("hello\0\x34\x12\0\0", 10)));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Text = Entry + 6, Word = Entry + 12;
  const std::string TextHex = "0x" + llvm::utohexstr(Text);
  const std::string WordHex = "0x" + llvm::utohexstr(Word);

  // The string reads where it starts, however short.
  EXPECT_EQ(takeString(neverd_string_at(Session, Text, nullptr)),
            "{\"addr\":\"" + TextHex +
                "\",\"chars\":5,\"encoding\":\"ascii\",\"length\":5,"
                "\"unit\":1,\"value\":\"hello\"}");
  EXPECT_EQ(neverd_string_at(Session, Text + 5, nullptr), nullptr);

  // Values of a size, strings in an encoding and undefined bytes.
  ASSERT_EQ(neverd_item_set(Session, Word, "{\"kind\":\"word\"}"), 0)
      << takeString(neverd_last_error(Session));
  ASSERT_EQ(neverd_item_set(Session, Text,
                            "{\"kind\":\"string\",\"encoding\":\"utf-8\","
                            "\"size\":6}"),
            0)
      << takeString(neverd_last_error(Session));
  EXPECT_EQ(takeString(neverd_items_json(Session)),
            "[{\"addr\":\"" + TextHex +
                "\",\"encoding\":\"utf-8\",\"kind\":\"string\","
                "\"size\":6},{\"addr\":\"" +
                WordHex + "\",\"kind\":\"word\",\"size\":2}]");
  // An item may not share bytes with another, a string ends in its
  // terminator, and a kind is one the tables name.
  EXPECT_EQ(neverd_item_set(Session, Text + 2, "{\"kind\":\"byte\"}"), -1);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("overlaps"),
            std::string::npos);
  EXPECT_EQ(neverd_item_set(Session, Text,
                            "{\"kind\":\"string\",\"encoding\":\"utf-8\","
                            "\"size\":5}"),
            -1);
  EXPECT_EQ(neverd_item_set(Session, Word, "{\"kind\":\"oword\"}"), -1);
  // Four bytes remain in the segment: a dword fits, a qword does not.
  EXPECT_EQ(neverd_item_set(Session, Word, "{\"kind\":\"qword\"}"), -1);
  EXPECT_NE(takeString(neverd_last_error(Session)).find("segment"),
            std::string::npos);
  EXPECT_EQ(neverd_item_set(Session, Word, "{\"kind\":\"dword\"}"), 0);
  ASSERT_EQ(
      neverd_item_set(Session, Word, "{\"kind\":\"undefined\",\"size\":4}"), 0);
  // Undefined bytes give way to an item and stay undefined around it.
  ASSERT_EQ(neverd_item_set(Session, Word + 1, "{\"kind\":\"byte\"}"), 0)
      << takeString(neverd_last_error(Session));
  const std::string ByteHex = "0x" + llvm::utohexstr(Word + 1);
  const std::string RestHex = "0x" + llvm::utohexstr(Word + 2);
  EXPECT_EQ(takeString(neverd_items_json(Session)),
            "[{\"addr\":\"" + TextHex +
                "\",\"encoding\":\"utf-8\",\"kind\":\"string\","
                "\"size\":6},{\"addr\":\"" +
                WordHex + "\",\"kind\":\"undefined\",\"size\":1},{\"addr\":\"" +
                ByteHex + "\",\"kind\":\"byte\",\"size\":1},{\"addr\":\"" +
                RestHex + "\",\"kind\":\"undefined\",\"size\":2}]");
  // A span lists the items that share a byte with it, those reaching into it
  // from before included, and nothing past them.
  const auto range = [&](neverd_va_t Begin, neverd_va_t End) {
    return takeString(neverd_items_range_json(Session, Begin, End));
  };
  const std::string UndefinedRow =
      "{\"addr\":\"" + WordHex + "\",\"kind\":\"undefined\",\"size\":1}";
  const std::string ByteRow =
      "{\"addr\":\"" + ByteHex + "\",\"kind\":\"byte\",\"size\":1}";
  const std::string RestRow =
      "{\"addr\":\"" + RestHex + "\",\"kind\":\"undefined\",\"size\":2}";
  EXPECT_EQ(range(Word, Word + 1), "[" + UndefinedRow + "]");
  EXPECT_EQ(range(Word + 1, Word + 2), "[" + ByteRow + "]");
  EXPECT_EQ(range(Word, Word + 3),
            "[" + UndefinedRow + "," + ByteRow + "," + RestRow + "]");
  EXPECT_EQ(range(Word + 3, Word + 4), "[" + RestRow + "]");
  // The string's terminator is the byte before the word.
  const std::string TextRow = "{\"addr\":\"" + TextHex +
                              "\",\"encoding\":\"utf-8\",\"kind\":"
                              "\"string\",\"size\":6}";
  EXPECT_EQ(range(Word - 1, Word), "[" + TextRow + "]");
  EXPECT_EQ(range(Text + 3, Text + 4), "[" + TextRow + "]");
  EXPECT_EQ(range(Word + 4, Word + 8), "[]");
  EXPECT_EQ(range(Word, Word), "[]");
  EXPECT_EQ(range(Word + 2, Word), "[]");

  // Saved, the items come back with the input.
  ASSERT_EQ(neverd_items_save(Session), 0)
      << takeString(neverd_last_error(Session));
  const std::string Saved = takeString(neverd_items_json(Session));
  {
    neverd_session_t Reopened = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Reopened, Input.c_str()), 1);
    EXPECT_EQ(takeString(neverd_items_json(Reopened)), Saved);
    neverd_session_destroy(Reopened);
  }
  ASSERT_EQ(neverd_item_clear(Session, Word), 0);
  EXPECT_EQ(neverd_item_clear(Session, Word), -1);
}

TEST_F(SessionCAPITest, UserCodeItemsValidateInstructionsAndPersist) {
  for (bool Arm64 : {false, true}) {
    SCOPED_TRACE(Arm64);
    const std::string Tail =
        Arm64 ? std::string("\x1f\x20\x03\xd5\xc0\x03\x5f\xd6\x0f", 9)
              : std::string("\x90\x48\x83\xc4\x28\xc3\x0f", 7);
    const auto Input = write(Arm64 ? "code-arm64.elf" : "code-x64.elf",
                             makeNativeELF(Arm64, 0x400000, Tail));
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    const auto Start = neverd_session_entry_addr(Session) + (Arm64 ? 8 : 6);
    const int FirstSize = Arm64 ? 4 : 1;
    ASSERT_EQ(neverd_item_set(Session, Start, "{\"kind\":\"code\"}"), 0)
        << takeString(neverd_last_error(Session));
    auto Rows = llvm::json::parse(takeString(neverd_items_json(Session)));
    ASSERT_TRUE(Rows && Rows->getAsArray());
    ASSERT_EQ(Rows->getAsArray()->size(), 1u);
    EXPECT_EQ(Rows->getAsArray()->front().getAsObject()->getInteger("size"),
              FirstSize);
    const auto Before = takeString(neverd_items_json(Session));
    EXPECT_EQ(neverd_item_set(Session, Start, "{\"kind\":\"code\",\"size\":2}"),
              -1);
    EXPECT_EQ(neverd_item_set(Session, Start + Tail.size() - 1,
                              "{\"kind\":\"code\"}"),
              -1);
    EXPECT_EQ(takeString(neverd_items_json(Session)), Before);
    const auto Next = Start + FirstSize;
    ASSERT_EQ(neverd_item_set(Session, Next, "{\"kind\":\"code\"}"), 0);
    ASSERT_EQ(neverd_items_save(Session), 0);
    const auto Saved = takeString(neverd_items_json(Session));
    neverd_session_t Reopened = neverd_session_create();
    ASSERT_EQ(neverd_session_load(Reopened, Input.c_str()), 1);
    EXPECT_EQ(takeString(neverd_items_json(Reopened)), Saved);
    neverd_session_destroy(Reopened);
    // A code definition is presentation state, not a new function entry.
    EXPECT_LT(neverd_func_find_by_addr(Session, Start), 0);
  }
}

TEST_F(SessionCAPITest, SignatureJSONPreservesASCIINameAndMatchFields) {
  expectSignatureJSONName("ascii_function");
}

TEST_F(SessionCAPITest, SignatureJSONPreservesUnicodeNameAndMatchFields) {
  expectSignatureJSONName("\xe5\x87\xbd\xe6\x95\xb0_caf\xc3\xa9");
}

TEST_F(SessionCAPITest, SignatureJSONListsTheRoutinesOtherNames) {
  // One routine the library defines under three names: the match takes the
  // public one and lists the others.
  expectSignatureJSONName("puts", " :0000 __IO_puts_internal :0000 _IO_puts",
                          {"_IO_puts", "__IO_puts_internal"});
}

TEST_F(SessionCAPITest, SignatureCannotReplaceAStatedHexPlaceholderName) {
  for (const std::string Name : {"sub_400078", "func_aabb", "entry"}) {
    SCOPED_TRACE(Name);
    const auto Input = write(Name + ".elf", makeNamedNativeELF(Name));
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    ASSERT_EQ(neverd_func_count(Session), 1);
    const auto Pattern = write(
        "identity.pat", "B807000000C3 00 0000 0006 :0000 library_guess\n");
    ASSERT_EQ(neverd_apply_signature_file(Session, Pattern.c_str()), 1);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), Name);
    ASSERT_EQ(neverd_rename_func(Session, Name.c_str(), "user_choice"), 0);
    ASSERT_EQ(neverd_apply_signature_file(Session, Pattern.c_str()), 1);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "user_choice");
    write(Name + ".elf.neverd/renames.json", "[]");
    ASSERT_EQ(neverd_renames_load(Session), 0);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), Name);
  }
}

TEST_F(SessionCAPITest,
       SignatureCandidatesStaySeparateFromNamesAcrossDiscoveryAndReload) {
  const auto Input = write("stripped-identity.elf", makeNativeELF(false));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const auto Entry = neverd_session_entry_addr(Session);
  const auto Pattern =
      write("identity.pat", "B807000000C3 00 0000 0006 :0000 library_guess\n");
  ASSERT_EQ(neverd_apply_signature_file(Session, Pattern.c_str()), 1);
  ASSERT_EQ(neverd_session_analyze(Session), 1)
      << takeString(neverd_last_error(Session));
  const int Index = neverd_func_find_by_addr(Session, Entry);
  ASSERT_GE(Index, 0);
  const auto Original = "sub_" + llvm::utohexstr(Entry);
  EXPECT_EQ(takeString(neverd_func_name(Session, Index)), Original);
  ASSERT_EQ(neverd_rename_addr(Session, Entry, "user_choice"), 0);
  write("stripped-identity.elf.neverd/renames.json", "[]");
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, Index)), Original);
  write("identity.pat", "B809000000C3 00 0000 0006 :0000 other_guess\n");
  ASSERT_EQ(neverd_apply_signature_file(Session, Pattern.c_str()), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, Index)),
            "sub_" + llvm::utohexstr(Entry));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  EXPECT_EQ(neverd_sig_match_count(Session), 0);
}

TEST_F(SessionCAPITest, SignaturesMatchARoutineOnlyACallReveals) {
  // A stripped program without sections lists no function at all; its entry
  // calls a routine no table names.  Signatures are tried where the
  // pipeline's detector would find functions, so its candidate is still
  // found.
  const std::string Body("\xe8\x01\x00\x00\x00\xc3"  // call helper; ret
                         "\xb8\x2a\x00\x00\x00\xc3", // helper: mov eax, 42
                         12);
  const auto Input =
      write("calls-helper.elf", makeNativeELF(false, 0x400000, {}, Body));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1)
      << takeString(neverd_last_error(Session));
  const neverd_va_t Entry = neverd_session_entry_addr(Session);
  ASSERT_EQ(neverd_func_count(Session), 0);
  const auto Pattern =
      write("helper.pat", "B82A000000C3 00 0000 0006 :0000 helper_routine\n");

  ASSERT_EQ(neverd_apply_signature_file(Session, Pattern.c_str()), 1)
      << takeString(neverd_last_error(Session));

  auto Parsed = llvm::json::parse(takeString(neverd_sig_matches_json(Session)));
  ASSERT_TRUE(static_cast<bool>(Parsed)) << llvm::toString(Parsed.takeError());
  const auto *Matches = Parsed->getAsArray();
  ASSERT_NE(Matches, nullptr);
  ASSERT_EQ(Matches->size(), 1u);
  const auto *Match = (*Matches)[0].getAsObject();
  ASSERT_NE(Match, nullptr);
  EXPECT_EQ(Match->getString("name"), "helper_routine");
  uint64_t Address = 0;
  ASSERT_FALSE(Match->getString("addr").value_or("").drop_front(2).getAsInteger(
      16, Address));
  EXPECT_EQ(Address, Entry + 6);
}

TEST_F(SessionCAPITest, LargeAnnotationSidecarReadsWithoutTruncation) {
  const auto Input = write("long-notes.elf", makeNamedNativeELF("entry"));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  // Cross multiple sidecar read blocks, with an incomplete final block.
  constexpr size_t ChunkBytes = neverd::limits::support::kProjectStreamBytes;
  std::string Text(2 * ChunkBytes + 17, 'x');
  Text[ChunkBytes - 1] = 'a';
  Text[ChunkBytes] = 'b';
  const std::string Rows = "[\r\n{\"addr\":37,\"text\":\"" + Text + "\"}\r\n]";
  write("long-notes.elf.neverd/annotations.json", Rows);
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  EXPECT_EQ(takeString(neverd_annotation_get(Session, 37)), Text);

  write("long-notes.elf.neverd/annotations.json", Rows + "!");
  EXPECT_NE(neverd_annotations_load(Session), 0);
  EXPECT_EQ(takeString(neverd_annotation_get(Session, 37)), Text);
}

TEST_F(SessionCAPITest, AnnotationsPreserveExactNumericAddressKeys) {
  const auto Input = write("integer-notes.elf", makeNamedNativeELF("entry"));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  const std::map<uint64_t, std::string> Expected = {
      {37, "small"},
      {uint64_t(1) << 53 | 1, "above_binary64_exact_range"},
      {static_cast<uint64_t>(std::numeric_limits<int64_t>::max()),
       "signed_maximum"},
      {uint64_t(1) << 63 | 1, "unsigned_low_bit"},
      {std::numeric_limits<uint64_t>::max(), "unsigned_maximum"}};
  std::string Rows = "[";
  for (const auto &[Address, Text] : Expected) {
    if (Rows.size() > 1)
      Rows += ',';
    Rows +=
        "{\"addr\":" + std::to_string(Address) + ",\"text\":\"" + Text + "\"}";
  }
  Rows += ']';
  write("integer-notes.elf.neverd/annotations.json", Rows);
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  for (const auto &[Address, Text] : Expected)
    EXPECT_EQ(takeString(neverd_annotation_get(Session, Address)), Text);
  for (uint64_t Other :
       {uint64_t(1) << 53, uint64_t(1) << 63, (uint64_t(1) << 63) + 2,
        std::numeric_limits<uint64_t>::max() - 1})
    EXPECT_TRUE(takeString(neverd_annotation_get(Session, Other)).empty());
  expectPersistedRows(takeString(neverd_annotations_json(Session)), "text",
                      Expected);
  ASSERT_EQ(neverd_annotations_save(Session), 0);
  expectPersistedRows(readSidecar("integer-notes.elf.neverd/annotations.json"),
                      "text", Expected);
  for (const auto &Item : Expected)
    neverd_annotation_remove(Session, Item.first);
  ASSERT_EQ(neverd_annotations_load(Session), 0);
  expectPersistedRows(takeString(neverd_annotations_json(Session)), "text",
                      Expected);
  for (const auto &[Address, Text] : Expected)
    EXPECT_EQ(takeString(neverd_annotation_get(Session, Address)), Text);
}

TEST_F(SessionCAPITest, NumericRenameReachesExactHighAddressFunction) {
  constexpr uint64_t Base = 0xffff800000000000ULL;
  const auto Input =
      write("integer-rename.elf", makeNamedNativeELF("entry", Base));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_EQ(neverd_func_count(Session), 1);
  const neverd_va_t Entry = neverd_session_entry_addr(Session);
  ASSERT_EQ(Entry, Base + sizeof(llvm::object::ELF64LE::Ehdr) +
                       sizeof(llvm::object::ELF64LE::Phdr));
  ASSERT_EQ(neverd_func_entry(Session, 0), Entry);
  ASSERT_EQ(takeString(neverd_func_name(Session, 0)), "entry");
  write("integer-rename.elf.neverd/renames.json",
        "[{\"addr\":" + std::to_string(Entry) +
            ",\"renamed\":\"high_renamed\"}]");
  ASSERT_EQ(neverd_renames_load(Session), 0);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "high_renamed");
  EXPECT_EQ(neverd_func_find_by_name(Session, "high_renamed"), 0);
  EXPECT_EQ(neverd_func_find_by_addr(Session, Entry), 0);
  const std::map<uint64_t, std::string> Expected = {{Entry, "high_renamed"}};
  expectPersistedRows(takeString(neverd_renames_json(Session)), "renamed",
                      Expected);
  ASSERT_EQ(neverd_renames_save(Session), 0);
  expectPersistedRows(readSidecar("integer-rename.elf.neverd/renames.json"),
                      "renamed", Expected);
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_EQ(neverd_func_count(Session), 1);
  EXPECT_EQ(neverd_func_entry(Session, 0), Entry);
  EXPECT_EQ(takeString(neverd_func_name(Session, 0)), "high_renamed");
  EXPECT_EQ(neverd_func_find_by_name(Session, "high_renamed"), 0);
  expectPersistedRows(takeString(neverd_renames_json(Session)), "renamed",
                      Expected);
}

TEST_F(SessionCAPITest, PersistedAddressEncodingsKeepCanonicalSaveRoundTrips) {
  const auto Input = write("encodings.elf", makeNamedNativeELF("entry"));
  ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
  ASSERT_EQ(neverd_func_count(Session), 1);
  constexpr uint64_t Entry = 0x400078;
  ASSERT_EQ(neverd_session_entry_addr(Session), Entry);
  ASSERT_EQ(neverd_func_entry(Session, 0), Entry);
  struct Encoding {
    const char *Annotation;
    const char *Rename;
  };
  const Encoding Encodings[] = {{"37", "4194424"},
                                {"37.0", "4194424.0"},
                                {"\"0x25\"", "\"0x400078\""},
                                {"\"25\"", "\"400078\""},
                                {"\"0X25\"", "\"0X400078\""}};
  unsigned Index = 0;
  for (const auto &Value : Encodings) {
    SCOPED_TRACE(Value.Annotation);
    const std::string Text = "note_" + std::to_string(Index);
    const std::string Name = "renamed_" + std::to_string(Index++);
    write("encodings.elf.neverd/annotations.json",
          "[{\"addr\":" + std::string(Value.Annotation) + ",\"text\":\"" +
              Text + "\"}]");
    write("encodings.elf.neverd/renames.json",
          "[{\"addr\":" + std::string(Value.Rename) + ",\"renamed\":\"" + Name +
              "\"}]");
    ASSERT_EQ(neverd_annotations_load(Session), 0);
    ASSERT_EQ(neverd_renames_load(Session), 0);
    EXPECT_EQ(takeString(neverd_annotation_get(Session, 37)), Text);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), Name);
    EXPECT_EQ(neverd_func_find_by_name(Session, Name.c_str()), 0);
    const std::map<uint64_t, std::string> Notes = {{37, Text}};
    const std::map<uint64_t, std::string> Renames = {{Entry, Name}};
    expectPersistedRows(takeString(neverd_annotations_json(Session)), "text",
                        Notes);
    expectPersistedRows(takeString(neverd_renames_json(Session)), "renamed",
                        Renames);
    ASSERT_EQ(neverd_annotations_save(Session), 0);
    ASSERT_EQ(neverd_renames_save(Session), 0);
    expectPersistedRows(readSidecar("encodings.elf.neverd/annotations.json"),
                        "text", Notes);
    expectPersistedRows(readSidecar("encodings.elf.neverd/renames.json"),
                        "renamed", Renames);
    ASSERT_EQ(neverd_session_load(Session, Input.c_str()), 1);
    ASSERT_EQ(neverd_func_count(Session), 1);
    EXPECT_EQ(neverd_func_entry(Session, 0), Entry);
    EXPECT_EQ(takeString(neverd_func_name(Session, 0)), Name);
    EXPECT_EQ(neverd_func_find_by_name(Session, Name.c_str()), 0);
    EXPECT_EQ(takeString(neverd_annotation_get(Session, 37)), Text);
    expectPersistedRows(takeString(neverd_annotations_json(Session)), "text",
                        Notes);
    expectPersistedRows(takeString(neverd_renames_json(Session)), "renamed",
                        Renames);
  }
}

#ifndef _WIN32
TEST_F(SessionCAPITest, ProjectPreparationReportsSetupFailures) {
  const auto Input = write("project-input.bin", "input");
  const auto Folder = neverd::project_files::folder(Input);
  std::filesystem::create_directories(Folder / "local");
  const auto Setup = Folder / ".gitignore";
  // A missing target parent makes file creation fail without relying on
  // permission bits (which privileged test processes can bypass).
  std::filesystem::create_symlink(Folder / "missing" / "ignore", Setup);
  EXPECT_EQ(neverd::project_files::prepare(Input),
            std::make_error_code(std::errc::io_error));
  EXPECT_FALSE(std::filesystem::exists(Folder / ".gitattributes"));
  std::filesystem::remove(Setup);
  // A self-referential link makes the existence query itself fail.
  std::filesystem::create_symlink(Setup.filename(), Setup);
  EXPECT_TRUE(neverd::project_files::prepare(Input));
  std::filesystem::remove(Setup);
  EXPECT_FALSE(neverd::project_files::prepare(Input));
  EXPECT_TRUE(std::filesystem::is_regular_file(Setup));
  EXPECT_TRUE(std::filesystem::is_regular_file(Folder / ".gitattributes"));
}
#endif

/// The LLVM C unit of a session restricted to \p Entry of the windows-eh
/// corpus image \p Image, or nothing when the corpus is absent.
std::optional<std::string> restrictedLLVMC(neverd_session_t Session,
                                           llvm::StringRef Image,
                                           neverd_va_t Entry) {
  if (NEVERD_BINARY_CORPUS_ROOT[0] == '\0')
    return std::nullopt;
  const auto Path = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh" / Image.str();
  if (!std::filesystem::exists(Path))
    return std::nullopt;
  neverd_session_restrict_function(Session, Entry);
  std::string Unit = takeString(neverd_decompile_all(
      Session, Path.string().c_str(), /*UseLlvmRoute=*/1, 0, 0));
  EXPECT_FALSE(Unit.empty()) << takeString(neverd_last_error(Session));
  return Unit;
}

TEST_F(SessionCAPITest, RestrictedLLVMCPrintsANativeRegistrationFrame) {
  // xcpt4's /Od function at 0x405A80, a __try/__except inside a
  // __try/__finally, is lowered natively when it is the selection.
  const auto Unit =
      restrictedLLVMC(Session,
                      "msvc/x86/native/no-gs/o0/windows-seh-tests/"
                      "xcpt4-msvc-x86-native-no-gs-o0.exe",
                      0x405A80);
  if (!Unit)
    GTEST_SKIP() << "the windows-eh corpus is not configured";
  EXPECT_EQ(Unit->find("neverd.not-decompiled"), std::string::npos) << *Unit;
  EXPECT_NE(Unit->find("__finally"), std::string::npos) << *Unit;
  EXPECT_NE(Unit->find("GetExceptionInformation()"), std::string::npos)
      << *Unit;
  EXPECT_EQ(Unit->find("seh_scope"), std::string::npos) << *Unit;
}

TEST_F(SessionCAPITest, RestrictedLLVMCReadsAnUnloweredSelectionsAnalysisView) {
  // The /O2 /GS function at 0x405050 keeps an EH4 frame whose native
  // lowering does not take: its unit prints the analysis view's scopes,
  // not machine-level C without a __try.
  const auto Unit = restrictedLLVMC(Session,
                                    "msvc/x86/native/gs/o2/windows-seh-tests/"
                                    "xcpt4-msvc-x86-native-gs-o2.exe",
                                    0x405050);
  if (!Unit)
    GTEST_SKIP() << "the windows-eh corpus is not configured";
  EXPECT_NE(Unit->find("__try"), std::string::npos) << *Unit;
  EXPECT_EQ(Unit->find("not lowered"), std::string::npos) << *Unit;
}

} // namespace
