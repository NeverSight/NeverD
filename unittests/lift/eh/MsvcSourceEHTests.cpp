//===- MsvcSourceEHTests.cpp - Microsoft C++ exceptions as runnable C ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// C++ fixtures built for x64 and ARM64 Windows with Microsoft C++ exceptions
/// (__CxxFrameHandler3), part of which NeverD translates to HighC and to
/// LLVM C: the program built from that C, NeverD's support library
/// (neverd_eh_msvc) and the rest of the fixture must print what the original
/// prints. The cross-build uses clang and lld-link against import libraries
/// for the C and C++ runtimes. x64 runs under Wine or natively. ARM64 runs
/// on Windows ARM64 hosts and checks compilation and linking elsewhere.
//===----------------------------------------------------------------------===//

#include "WindowsSourceLane.h"
#include "gtest/gtest.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace neverd::windows_source;

/// Save this linked image and its linker PDB if this configuration fails.
/// A GoogleTest case runs several configurations in the same scratch directory.
auto keepFailedOriginal(const Scratch &Dir, std::string Configuration) {
  const auto *Test = testing::UnitTest::GetInstance()->current_test_info();
  const int First = Test->result()->total_part_count();
  return llvm::scope_exit(
      [&Dir, Test, First, Configuration = std::move(Configuration)] {
        const char *Root = std::getenv("NEVERD_TEST_MSVC_EH_FAILURES");
        if (!Root || !*Root)
          return;
        for (int I = First; I < Test->result()->total_part_count(); ++I) {
          if (!Test->result()->GetTestPartResult(I).failed())
            continue;
          llvm::SmallString<256> Destination(Root);
          llvm::sys::path::append(Destination, Test->name(), Configuration);
          const auto EC = llvm::sys::fs::create_directories(Destination);
          ASSERT_FALSE(EC) << Destination.str().str() << ": " << EC.message();
          for (const char *Name : {"original.exe", "original.pdb"}) {
            llvm::SmallString<256> File(Destination);
            llvm::sys::path::append(File, Name);
            const auto Error = llvm::sys::fs::copy_file(Dir.file(Name), File);
            EXPECT_FALSE(Error) << File.str().str() << ": " << Error.message();
          }
          return;
        }
      });
}

/// \p Source without its comments: the exception flow must be code.
std::string withoutComments(const std::string &Source) {
  return std::regex_replace(
      std::regex_replace(Source, std::regex(R"(/\*[\s\S]*?\*/)"), " "),
      std::regex(R"(//[^\n]*)"), "");
}

/// The routines the fixtures and the support library import, by the DLL
/// Windows and Wine export them from.
constexpr ImportLibrary Imports[] = {
    {"crt.lib", "LIBRARY msvcrt.dll\nEXPORTS\nprintf\nputs\nexit\nabort\n"
                "malloc\nfree\nmemcpy\nmemset\nstrlen\nfflush\n"},
    {"vcruntime.lib", "LIBRARY vcruntime140.dll\nEXPORTS\n__CxxFrameHandler3\n"
                      "_CxxThrowException\n__processing_throw\n"
                      "__std_terminate\n__std_type_info_destroy_list\n"
                      "__C_specific_handler\n"},
    {"msvcp.lib",
     "LIBRARY msvcp140.dll\nEXPORTS\n?uncaught_exceptions@std@@YAHXZ\n"},
};

/// What the C++ code of a fixture needs that the import libraries do not
/// give: operator delete, and the vftable of type_info the type descriptors
/// name, which vcruntime exports as data.
constexpr const char *Shims = R"cpp(
extern "C" void free(void *);
void operator delete(void *p, unsigned long long) noexcept { free(p); }
void operator delete(void *p) noexcept { free(p); }
extern "C" const void *const neverd_type_info_vftable[2]
    __asm__("??_7type_info@@6B@") = {0, 0};
)cpp";

/// The bytes of the PE \p Image as its headers and sections lay them out
/// from \p Base, \p Size of them: what LLVM C reads as the original loaded
/// image storage.
std::optional<std::string> imageStorage(const std::string &Image, uint64_t Base,
                                        uint64_t Size) {
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return std::nullopt;
  }
  const auto *COFF =
      llvm::dyn_cast<llvm::object::COFFObjectFile>(Binary->getBinary());
  if (!COFF || !COFF->getPE32PlusHeader())
    return std::nullopt;
  const uint64_t ImageBase = COFF->getImageBase();
  const llvm::StringRef File = COFF->getData();
  std::string Bytes(Size, '\0');
  auto Place = [&](uint64_t Address, llvm::StringRef Data) {
    for (uint64_t I = 0; I < Data.size(); ++I)
      if (Address + I >= Base && Address + I - Base < Size)
        Bytes[Address + I - Base] = Data[I];
  };
  Place(ImageBase, File.take_front(COFF->getPE32PlusHeader()->SizeOfHeaders));
  for (const llvm::object::SectionRef &Section : COFF->sections()) {
    const llvm::object::coff_section *Header = COFF->getCOFFSection(Section);
    llvm::ArrayRef<uint8_t> Contents;
    if (llvm::Error Error = COFF->getSectionContents(Header, Contents)) {
      llvm::consumeError(std::move(Error));
      return std::nullopt;
    }
    Place(ImageBase + Header->VirtualAddress,
          llvm::StringRef(reinterpret_cast<const char *>(Contents.data()),
                          Contents.size()));
  }
  return Bytes;
}

/// A C++ program part of which is translated: \p Source, built with
/// NEVERD_TRANSLATED defined, declares \p Functions only.
struct MsvcFixture {
  const char *Source = nullptr;
  std::vector<std::string> Functions;
  /// What the original prints, exiting with Status.
  std::string Expected;
  /// What it prints with the Microsoft runtime where
  /// that differs, as the runtime counts an exception caught before it
  /// copies a catch parameter, which the standard (and Wine's runtime)
  /// counts uncaught until the copy is made.
  std::string NativeExpected = {};
  /// How the original ends: 0, or the status of a program the runtime ends,
  /// as terminate() does.
  int Status = 0;
  /// Why Wine's runtime cannot stand for Microsoft's in running the original,
  /// if it cannot. The Wine lane then holds the translation to Expected and
  /// Status, which the native lane checks against the original.
  const char *WineDiffers = nullptr;
};

/// What a lane builds a translated program with: a C or assembly file to an
/// object, objects to a program, and a program run to what it printed.
struct LaneSteps {
  Machine Target = Machine::X64;
  std::function<int(const std::vector<std::string> &, const std::string &,
                    const std::string &)>
      CompileC;
  /// Links the objects to the program; what the linker printed goes to the
  /// last argument.
  std::function<int(const std::vector<std::string> &, const std::string &,
                    std::string &)>
      Link;
  std::function<int(const std::string &, std::string &)> Run;
  /// The options translated C compiles with besides the support library's
  /// directory: the headers a lane gives it.
  std::vector<std::string> COptions;
};

/// The functions a failed link of a translated program names as undefined,
/// as link.exe and lld-link report them. After the name, LNK2019 names a
/// referring function and LNK2001 ends the line. Prefer the decorated name
/// in parentheses. link.exe spells a symbol the PDB names alone
/// as that name, spaces and all: Rust's local drop glue
/// `core::ptr::drop_in_place<alloc::boxed::Box<dyn$<...>,...> >`, which no
/// object of the rest of the program defines and only its own C supplies.
std::vector<std::string> undefinedSymbols(const std::string &LinkOutput) {
  static const std::regex Undefined(
      R"re(unresolved external symbol (?:"[^"\r\n]*" \(([^\s()"]+)\)|([^"\s](?:[^\r\n]*?\S)?))(?: referenced|[ \t]*(?:[\r\n]|$))|undefined symbol: ([^\s]+))re");
  std::vector<std::string> Symbols;
  for (std::sregex_iterator It(LinkOutput.begin(), LinkOutput.end(), Undefined),
       End;
       It != End; ++It)
    Symbols.push_back((*It)[1].matched   ? (*It)[1].str()
                      : (*It)[2].matched ? (*It)[2].str()
                                         : (*It)[3].str());
  return Symbols;
}

// Local code labels get the Thumb bit from the PE linker too. Verify the
// relocated table against the instructions: adding the bit twice moves
// the protected range off the call without causing a link error.
TEST(MsvcSourceLinker, ThumbInvokeProtectsExactlyTheIndirectCall) {
  std::string Missing;
  const auto Tools = findBuildTools(NEVERD_TEST_CLANG, Missing);
  if (!Tools)
    GTEST_SKIP() << Missing;
  const Scratch Dir("neverd-thumb-invoke");
  ASSERT_FALSE(Dir.Path.empty());
  const auto Image = Dir.file("invoke.dll");
  std::vector<std::string> Objects;
  ASSERT_EQ(makeImportLibraries(*Tools, Dir, Imports, Objects, Machine::Arm),
            "");
  std::string Output;
  for (const std::string Name : {"neverd_eh_msvc.c", "neverd_eh_msvc_arm.S"}) {
    const auto Out = Dir.file(Name + ".obj");
    auto Args = targetArguments(Machine::Arm);
    Args.insert(Args.end(), {"-fms-extensions", "-fno-strict-aliasing", "-O2",
                             "-c", NEVERD_C_SUPPORT_DIR "/" + Name, "-o", Out});
    ASSERT_EQ(run(Tools->Clang, Args, Dir, Output), 0) << Output;
    Objects.push_back(Out);
  }
  std::vector<std::string> Link{"-dll", "-noentry", "-nodefaultlib",
                                "-out:" + Image,
                                "-export:neverd_eh_msvc_funcinfo,DATA"};
  Link.insert(Link.end(), Objects.begin(), Objects.end());
  ASSERT_EQ(run(Tools->Link, Link, Dir, Output), 0) << Output;
  auto File = llvm::object::ObjectFile::createObjectFile(Image);
  ASSERT_TRUE(static_cast<bool>(File)) << llvm::toString(File.takeError());
  const auto *COFF =
      llvm::dyn_cast<llvm::object::COFFObjectFile>(File->getBinary());
  ASSERT_TRUE(COFF && COFF->getPE32Header());
  uint32_t Pointer = 0;
  for (const auto &Export : COFF->export_directories()) {
    llvm::StringRef Name;
    if (auto Err = Export.getSymbolName(Name))
      FAIL() << llvm::toString(std::move(Err));
    if (Name == "neverd_eh_msvc_funcinfo")
      if (auto Err = Export.getExportRVA(Pointer))
        FAIL() << llvm::toString(std::move(Err));
  }
  ASSERT_NE(Pointer, 0u);
  auto Word = [&](uint32_t RVA) -> uint32_t {
    llvm::ArrayRef<uint8_t> Bytes;
    if (auto Err = COFF->getRvaAndSizeAsBytes(RVA, 4, Bytes)) {
      ADD_FAILURE() << llvm::toString(std::move(Err));
      return 0;
    }
    return llvm::support::endian::read32le(Bytes.data());
  };
  const auto Info = Word(Pointer);
  ASSERT_EQ(Word(Info), 0x19930522u);
  ASSERT_EQ(Word(Info + 20), 4u);
  const auto States = Word(Info + 24);
  const auto Call = Word(States + 8);
  ASSERT_EQ(Call & 1, 1u);
  EXPECT_EQ(Word(States + 12), 0u);
  EXPECT_EQ(Word(States + 16), Call + 2);
  EXPECT_EQ(Word(States + 20), UINT32_MAX);
  EXPECT_EQ(Word(Call - 1), 0x20004790u); // BLX R2; MOVS R0, #0
}

TEST(MsvcSourceLinker, CollectsTargetsReferencedByCodeAndUnwindTables) {
  // A reference from the unwind table alone has no referencing function
  // in link.exe's diagnostic, even when the object contains other calls.
  const auto Symbols = undefinedSymbols(
      "lf0.obj : error LNK2001: unresolved external symbol "
      "\"public: __cdecl Bad::~Bad(void)\" (??1Bad@@QEAA@XZ)\r\n"
      "hf0.obj : error LNK2019: unresolved external symbol "
      "\"void __cdecl f(void)\" (?f@@YAXXZ) referenced in function main\n"
      "hf1.obj : error LNK2019: unresolved external symbol "
      "core::ptr::drop_in_place<Foo<Bar> > referenced in function main\n"
      "lld-link: error: undefined symbol: hook\n"
      "program.exe : fatal error LNK1120: 5 unresolved externals\n"
      "lf1.obj : error LNK2001: unresolved external symbol cleanup");
  EXPECT_EQ(Symbols,
            (std::vector<std::string>{"??1Bad@@QEAA@XZ", "?f@@YAXXZ",
                                      "core::ptr::drop_in_place<Foo<Bar> >",
                                      "hook", "cleanup"}));
}

/// The links a translated program tries, each after translating the
/// functions of the image the one before found undefined.
constexpr unsigned kMaxLinkRounds = 6;

/// Translates \p F's functions in \p Original to HighC and to LLVM C, and
/// runs each program built from that C, the support library the CLI writes,
/// \p Rest and, for LLVM C, the original loaded image storage it names: it
/// must print \p Want and end as the original ends. A function of the image
/// the translated ones call that the rest of the program does not define, as
/// a Rust crate's own drop glue, is translated too, after a link that misses
/// it.
void expectRoutesRunAsOriginal(const MsvcFixture &F, const Scratch &Dir,
                               const std::string &Original,
                               const std::vector<std::string> &Rest,
                               const std::string &Want,
                               const LaneSteps &Steps) {
  const std::string Support = Dir.file("support");
  const std::string AssemblyFile = Steps.Target == Machine::Arm64
                                       ? "neverd_eh_msvc_aarch64.S"
                                       : "neverd_eh_msvc_x86_64.S";
  std::string Output;
  for (const bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
    const std::string Route = LLVMC ? "l" : "h";
    std::vector<std::string> Objects;
    std::map<std::string, std::pair<uint64_t, uint64_t>> Images;
    std::set<std::string> Asked;
    // Each object's C, by the object's file name, which a linker names in
    // what it reports.
    std::map<std::string, std::string> Units;
    auto Translate = [&](const std::string &Function) {
      SCOPED_TRACE(Function);
      const std::string Stem = Route + "f" + std::to_string(Asked.size());
      Asked.insert(Function);
      const std::string C = Dir.file(Stem + ".c");
      std::vector<std::string> Decompile{"decompile", "--func", Function,
                                         "--support-dir", Support};
      if (LLVMC)
        Decompile.push_back("--llvm");
      Decompile.insert(Decompile.end(), {"--language=c", "-o", C, Original});
      ASSERT_EQ(run(NEVERD_BINARY, Decompile, Dir, Output), 0) << Output;
      auto Text = llvm::MemoryBuffer::getFile(C);
      ASSERT_TRUE(static_cast<bool>(Text));
      const std::string Translated = (*Text)->getBuffer().str();
      ASSERT_FALSE(llvm::StringRef(Translated).contains("neverd.analysis-only"))
          << Translated;
      // A successful cross-link alone cannot exercise an unavailable
      // argument on just one edge of a catch continuation.
      if (Steps.Target == Machine::Arm64)
        EXPECT_FALSE(llvm::StringRef(Translated).contains("no recovered"))
            << Translated;
      if (llvm::is_contained(F.Functions, Function))
        EXPECT_TRUE(llvm::StringRef(Translated)
                        .contains("/* neverd.support: neverd_eh_msvc.c "
                                  "neverd_eh_msvc.h " +
                                  AssemblyFile + " "))
            << Translated;
      static const std::regex Storage(
          R"re(/\* neverd\.image: 0x([0-9A-Fa-f]+) \(original loaded image storage\) \*/\s*(?:_Alignas\(\d+\)\s*)?extern uint8_t (\w+)\[(\d+)\])re");
      for (std::sregex_iterator
               It(Translated.begin(), Translated.end(), Storage),
           End;
           It != End; ++It) {
        // Each function's C declares as much of the storage as it reads.
        std::pair<uint64_t, uint64_t> &Extent = Images[(*It)[2]];
        Extent.first = std::stoull((*It)[1].str(), nullptr, 16);
        Extent.second =
            std::max<uint64_t>(Extent.second, std::stoull((*It)[3].str()));
      }
      // The C, compiled without its comments.
      const std::string Code = Dir.file(Stem + "_code.c");
      ASSERT_TRUE(writeFile(Code, withoutComments(Translated)));
      const std::string Object = Dir.file(Stem + ".obj");
      Units[Stem + ".obj"] = Translated;
      std::vector<std::string> Options = Steps.COptions;
      Options.insert(Options.end(), {"-O1", "-I", Support, "-Wno-everything"});
      ASSERT_EQ(Steps.CompileC(Options, Code, Object), 0) << Translated;
      Objects.push_back(Object);
    };
    for (const std::string &Function : F.Functions)
      ASSERT_NO_FATAL_FAILURE(Translate(Function));
    const std::string FrameHandler = Dir.file(Route + "neverd_eh_msvc.obj");
    const std::string Trampoline = Dir.file(Route + "trampoline.obj");
    std::vector<std::string> SupportOptions = Steps.COptions;
    SupportOptions.insert(SupportOptions.end(), {"-O2", "-I", Support});
    ASSERT_EQ(Steps.CompileC(SupportOptions, Support + "/neverd_eh_msvc.c",
                             FrameHandler),
              0);
    ASSERT_EQ(Steps.CompileC({}, Support + "/" + AssemblyFile, Trampoline), 0);
    const std::string Program = Dir.file(Route + "translated.exe");
    int Linked = -1;
    std::string Printed;
    // The storage objects built from this original, by the extent each
    // holds: a lane builds its fixture at several levels in one directory.
    std::map<std::string, std::pair<uint64_t, uint64_t>> Built;
    for (unsigned Round = 0; Round < kMaxLinkRounds && Linked != 0; ++Round) {
      std::vector<std::string> Linking = Objects;
      for (const auto &[Name, Extent] : Images) {
        const std::string Object = Dir.file(Route + Name + "_image.obj");
        const auto Known = Built.find(Name);
        if (Known == Built.end() || Known->second != Extent) {
          const std::optional<std::string> Bytes =
              imageStorage(Original, Extent.first, Extent.second);
          ASSERT_TRUE(Bytes.has_value()) << Name;
          const std::string Raw = Dir.file(Route + Name + ".bin");
          ASSERT_TRUE(writeFile(Raw, *Bytes));
          // The assembler reads a backslash in a string as an escape.
          llvm::SmallString<128> Slashed(Raw);
          llvm::sys::path::native(Slashed, llvm::sys::path::Style::posix);
          const std::string Assembly = Dir.file(Route + Name + "_image.S");
          ASSERT_TRUE(writeFile(Assembly, ".section .rdata,\"dr\"\n.globl " +
                                              Name + "\n.p2align 4\n" + Name +
                                              ":\n.incbin \"" +
                                              Slashed.str().str() + "\"\n"));
          ASSERT_EQ(Steps.CompileC({}, Assembly, Object), 0);
          Built[Name] = Extent;
        }
        Linking.push_back(Object);
      }
      Linking.insert(Linking.end(), Rest.begin(), Rest.end());
      Linking.insert(Linking.end(), {FrameHandler, Trampoline});
      Linked = Steps.Link(Linking, Program, Printed);
      if (Linked == 0)
        break;
      bool Added = false;
      for (const std::string &Symbol : undefinedSymbols(Printed))
        if (!Asked.count(Symbol)) {
          ASSERT_NO_FATAL_FAILURE(Translate(Symbol));
          Added = true;
        }
      if (!Added)
        break;
    }
    // The C of each object the linker names, for the reference it left.
    std::string Named;
    for (const auto &[File, Text] : Units)
      if (llvm::StringRef(Printed).contains(File))
        Named += "\n" + File + ":\n" + Text;
    ASSERT_EQ(Linked, 0) << Printed << Named;
    if (Steps.Target == Machine::Arm64 && !Steps.Run)
      continue;
    std::string Actual;
    const int Status = Steps.Run(Program, Actual);
    // The C of each translated object, for a program that ends otherwise.
    std::string All;
    if (Status != F.Status || Actual != Want)
      for (const auto &[File, Text] : Units)
        All += "\n" + File + ":\n" + Text;
    EXPECT_EQ(Status, F.Status) << Actual << All;
    EXPECT_EQ(Actual, Want) << (Status == F.Status ? All : std::string());
  }
}

/// Builds \p F's fixture with MSVC, as __CxxFrameHandler4 tables (MSVC's own
/// for x64) and as __CxxFrameHandler3 ones (/d2FH4-), at /Od and /O2, links
/// every program with the Microsoft runtime and runs it on this host; the
/// translated C builds with clang. Only x64 Windows calls it.
[[maybe_unused]] void expectNativeRunsAsOriginal(const MsvcFixture &F) {
  const std::string Clang = NEVERD_TEST_CLANG;
  const auto CL = llvm::sys::findProgramByName("cl");
  if (!CL || Clang.empty() || !llvm::sys::fs::can_execute(Clang))
    GTEST_SKIP() << "needs cl, as the MSVC developer environment gives it, "
                    "and clang";
  const Scratch Dir("neverd-msvc-source-eh");
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Source = Dir.file("fixture.cpp");
  ASSERT_TRUE(writeFile(Source, F.Source));
  std::string Output;
  // The fixture's own entry stands for the runtime's under Wine: here the
  // runtime starts the program. The fixtures throw from extern "C"
  // functions, which /EHsc would let cl assume never throw, as clang does
  // not: its tables would leave out the locals such a call unwinds, and a
  // throw through it would end the program. Each test's compiles share one
  // program database of their own, as tests run side by side.
  const std::vector<std::string> Runtime{"/nologo",
                                         "/EHs",
                                         "/MD",
                                         "/Zi",
                                         "/Fd" + Dir.file("fixture.pdb"),
                                         "/DNEVERD_NATIVE_CRT",
                                         "/DmainCRTStartup=neverd_wine_entry"};
  // printf of the legacy C library, and the C++ library's
  // std::uncaught_exceptions, which the fixtures declare themselves.
  const std::vector<std::string> Libraries{"legacy_stdio_definitions.lib",
                                           "msvcprt.lib"};
  LaneSteps Steps;
  Steps.CompileC = [&](const std::vector<std::string> &Options,
                       const std::string &In, const std::string &Object) {
    std::vector<std::string> Args{"--target=x86_64-pc-windows-msvc",
                                  "-fms-extensions"};
    Args.insert(Args.end(), Options.begin(), Options.end());
    Args.insert(Args.end(), {"-c", In, "-o", Object});
    const int Status = run(Clang, Args, Dir, Output);
    EXPECT_EQ(Status, 0) << Output;
    return Status;
  };
  Steps.Link = [&](const std::vector<std::string> &Objects,
                   const std::string &Image, std::string &Printed) {
    std::vector<std::string> Args{"/nologo", "/MD", "/Fe" + Image};
    Args.insert(Args.end(), Objects.begin(), Objects.end());
    Args.insert(Args.end(), Libraries.begin(), Libraries.end());
    Args.insert(Args.end(), {"/link", "/DEBUG", "/INCREMENTAL:NO"});
    return run(*CL, Args, Dir, Printed);
  };
  Steps.Run = [&](const std::string &Image, std::string &Printed) {
    const int Status = run(Image, {}, Dir, Printed);
    Printed = withoutCarriageReturns(Printed);
    return Status;
  };
  for (const bool FH3 : {false, true})
    for (const char *Level : {"/Od", "/O2"}) {
      SCOPED_TRACE(FH3 ? "__CxxFrameHandler3" : "__CxxFrameHandler4");
      SCOPED_TRACE(Level);
      std::vector<std::string> Options = Runtime;
      Options.push_back(Level);
      if (FH3)
        Options.push_back("/d2FH4-");
      const std::string Whole = Dir.file("original.obj");
      std::vector<std::string> Args = Options;
      Args.insert(Args.end(), {"/c", Source, "/Fo" + Whole});
      ASSERT_EQ(run(*CL, Args, Dir, Output), 0) << Output;
      const std::string Original = Dir.file("original.exe");
      ASSERT_EQ(Steps.Link({Whole}, Original, Output), 0) << Output;
      const auto Capture = keepFailedOriginal(
          Dir, std::string(FH3 ? "FH3-" : "FH4-") + (Level + 1));
      std::string Want;
      ASSERT_EQ(Steps.Run(Original, Want), F.Status) << Want;
      ASSERT_EQ(Want, F.NativeExpected.empty() ? F.Expected : F.NativeExpected);
      const std::string Rest = Dir.file("rest.obj");
      Args = Options;
      Args.insert(Args.end(),
                  {"/DNEVERD_TRANSLATED", "/c", Source, "/Fo" + Rest});
      ASSERT_EQ(run(*CL, Args, Dir, Output), 0) << Output;
      expectRoutesRunAsOriginal(F, Dir, Original, {Rest}, Want, Steps);
    }
}

/// Cross-link both C views with the trampoline for the target. Run x64
/// under Wine and run ARM64 when the host can execute those PE files.
void checkClangRoutes(const MsvcFixture &F, Machine For) {
  std::string Missing;
  const auto Tools = For == Machine::Arm64
                         ? findBuildTools(NEVERD_TEST_CLANG, Missing)
                         : findLane(NEVERD_TEST_CLANG, Missing);
  if (!Tools)
    GTEST_SKIP() << Missing;
  const Scratch Dir("neverd-msvc-source-eh");
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Include = Dir.file("include");
  ASSERT_TRUE(writeHeaders(Include));
  std::vector<std::string> Libraries;
  std::string Output;
  ASSERT_EQ(makeImportLibraries(*Tools, Dir, Imports, Libraries, For), "");
  const std::string Source = Dir.file("fixture.cpp");
  const std::string ShimSource = Dir.file("shims.cpp");
  ASSERT_TRUE(writeFile(Source, F.Source));
  ASSERT_TRUE(writeFile(ShimSource, Shims));
  auto Target = targetArguments(For);
  Target.push_back("-fms-extensions");
  const std::vector<std::string> Cxx{"--driver-mode=g++", "-fexceptions",
                                     "-fcxx-exceptions", "-std=c++17"};
  auto Compile = [&](std::vector<std::string> Options, const std::string &In,
                     const std::string &Object) {
    std::vector<std::string> Args = Target;
    Args.insert(Args.end(), Options.begin(), Options.end());
    Args.insert(Args.end(), {"-c", In, "-o", Object});
    const int Status = run(Tools->Clang, Args, Dir, Output);
    EXPECT_EQ(Status, 0) << Output;
    return Status;
  };
  auto Link = [&](std::vector<std::string> Objects, const std::string &Image,
                  bool Debug) {
    std::vector<std::string> Args{"-nologo", "-entry:mainCRTStartup",
                                  "-subsystem:console", "-demangle:no",
                                  "-out:" + Image};
    if (Debug)
      Args.insert(Args.end(), {"-debug", "-pdb:" + Image + ".pdb"});
    Args.insert(Args.end(), Objects.begin(), Objects.end());
    Args.insert(Args.end(), Libraries.begin(), Libraries.end());
    return run(Tools->Link, Args, Dir, Output);
  };
  LaneSteps Steps;
  Steps.Target = For;
  Steps.CompileC = Compile;
  Steps.Link = [&](const std::vector<std::string> &Objects,
                   const std::string &Image, std::string &Printed) {
    const int Status = Link(Objects, Image, false);
    Printed = Output;
    return Status;
  };
  Steps.COptions = {"-isystem", Include};
  if (For == Machine::X64) {
    Steps.COptions.push_back("-DNEVERD_EH_MSVC_WINE_BUILTIN_CRT");
    Steps.Run = [&](const std::string &Image, std::string &Printed) {
      std::string Errors;
      const int Status = runUnderWine(*Tools, Image, Dir, Printed, Errors);
      if (Status != F.Status)
        Printed += Errors;
      return Status;
    };
  }
#if defined(_WIN32) && defined(_M_ARM64)
  else {
    Steps.Run = [&](const std::string &Image, std::string &Printed) {
      const int Status = run(Image, {}, Dir, Printed);
      Printed = withoutCarriageReturns(Printed);
      return Status;
    };
  }
#endif
  const std::string Shim = Dir.file("shims.obj");
  std::vector<std::string> ShimArgs = Cxx;
  ShimArgs.push_back("-O1");
  ASSERT_EQ(Compile(ShimArgs, ShimSource, Shim), 0);

  for (const char *Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level);
    // The original, and what it prints.
    std::vector<std::string> Options = Cxx;
    Options.push_back(Level);
    const std::string Whole = Dir.file("original.obj");
    ASSERT_EQ(Compile(Options, Source, Whole), 0);
    const std::string Original = Dir.file("original.exe");
    ASSERT_EQ(Link({Whole, Shim}, Original, true), 0) << Output;
    const auto &Expected = For == Machine::Arm64 && !F.NativeExpected.empty()
                               ? F.NativeExpected
                               : F.Expected;
    std::string Want = Expected;
    if (Steps.Run && (For == Machine::Arm64 || !F.WineDiffers)) {
      ASSERT_EQ(Steps.Run(Original, Want), F.Status) << Want;
      ASSERT_EQ(Want, Expected);
    }
    std::vector<std::string> RestOptions = Options;
    RestOptions.push_back("-DNEVERD_TRANSLATED");
    const std::string Rest = Dir.file("rest.obj");
    ASSERT_EQ(Compile(RestOptions, Source, Rest), 0);
    expectRoutesRunAsOriginal(F, Dir, Original, {Rest, Shim}, Want, Steps);
  }
}

/// Builds \p F's fixture at -O0 and -O2, translates its functions to HighC
/// and to LLVM C, and runs the program built from each C, the support library
/// the CLI writes and the rest of the fixture: it must print what the
/// original prints and end as it ends. On Windows MSVC builds the fixture and
/// the programs run on the host (expectNativeRunsAsOriginal); on Linux clang
/// builds it and they run under Wine.
void expectTranslatedRunsAsOriginal(const MsvcFixture &F) {
#if defined(_WIN32) && defined(_M_X64)
  expectNativeRunsAsOriginal(F);
#elif !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "runs x64 Windows programs under Wine on x86-64 Linux, or "
                  "natively on x64 Windows";
#else
  checkClangRoutes(F, Machine::X64);
#endif
}

/// A catch of a scalar, a cleanup its try runs on the way and the
/// continuation the catch returns to: each run of the function prints the
/// cleanup, and the thrown value comes back through the catch.
constexpr const char *ScalarFixture = R"cpp(
extern "C" int printf(const char *, ...);
extern "C" int puts(const char *);
extern "C" void exit(int);
struct Cleanup {
  ~Cleanup();
};
Cleanup::~Cleanup() { puts("cleanup"); }
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) int exception_demo(int fail) {
  try {
    Cleanup local;
    if (fail)
      throw 42;
    return 0;
  } catch (int value) {
    printf("caught %d\n", value);
    return value;
  }
}
#else
extern "C" int exception_demo(int fail);
#endif
int main() {
  printf("normal = %d\n", exception_demo(0));
  printf("exception = %d\n", exception_demo(1));
  return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
)cpp";

MsvcFixture scalarCatch() {
  return {ScalarFixture,
          {"exception_demo"},
          "cleanup\nnormal = 0\ncleanup\ncaught 42\nexception = 42\n"};
}

TEST(MsvcSourceEH, AScalarCatchRunsAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(scalarCatch());
}

TEST(MsvcSourceEH, Arm64SharedCatchReturnLinksInBothViews) {
  checkClangRoutes(scalarCatch(), Machine::Arm64);
}

/// Keep the first result across a wider call. Its fifth argument comes
/// from that result too. Throw from each call in turn to exercise every
/// path that bypasses a normal result load.
MsvcFixture callsOfDifferentSizes() {
  return {R"cpp(
extern "C" int printf(const char *, ...);
extern "C" void exit(int);
extern "C" __declspec(noinline) int step(int x) {
  if (x < 0)
    throw -x;
  return 3 * x + 1;
}
extern "C" __declspec(noinline)
int combine(int a, int b, int fail, int d, int e) {
  if (fail == 1)
    throw a + 2 * b + 3 * d + 4 * e;
  if (fail == 2)
    return -a;
  return a + b + d + e;
}
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) int chain(int seed, int fail) {
  try {
    int a = step(seed);
    int b = combine(a, seed, fail, seed + 1, a - 1);
    int c = step(b);
    return a + 10 * b + 100 * c;
  } catch (int n) {
    return step(n) + n;
  }
}
#else
extern "C" int chain(int seed, int fail);
#endif
int main() {
  printf("%d\n", chain(2, 0));
  printf("%d\n", chain(-5, 0));
  printf("%d\n", chain(3, 1));
  printf("%d\n", chain(4, 2));
  return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
)cpp",
          {"chain"},
          "5687\n21\n257\n53\n"};
}

TEST(MsvcSourceEH, TheFirstResultSurvivesAWiderCall) {
  expectTranslatedRunsAsOriginal(callsOfDifferentSizes());
}

TEST(MsvcSourceEH, Arm64CallsWithDifferentRecordsShareOneTry) {
  checkClangRoutes(callsOfDifferentSizes(), Machine::Arm64);
}

/// A destructor that throws while an exception unwinds its frame ends the
/// program, as the runtime's unwind ends it (__FrameUnwindFilter): the
/// translated frame's unwind action, run by the support library, throws
/// out of it.
constexpr const char *ThrowingCleanupFixture = R"cpp(
#ifdef NEVERD_NATIVE_CRT
#include <eh.h>
#endif
extern "C" int printf(const char *, ...);
extern "C" int fflush(void *);
extern "C" void exit(int);

struct Bad {
    int id;
    ~Bad() noexcept(false) {
        printf("~bad %d\n", id);
        fflush(0);
        if (id == 1)
            throw 7;
    }
};

extern "C" __declspec(noinline) void native_throw(int value) {
    if (value)
        throw value;
}

extern "C" int unwind_into(int value);
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) int unwind_into(int value) {
    try {
        Bad b{value};
        native_throw(value);
    } catch (int caught) {
        printf("caught %d\n", caught);
        return caught;
    }
    return 0;
}
#endif

int main() {
#ifdef NEVERD_NATIVE_CRT
    // Observe terminate itself. The UCRT's default abort can fail fast
    // instead of exiting with status 3.
    set_terminate([] {
        printf("terminated\n");
        fflush(0);
        exit(3);
    });
#endif
    printf("normal %d\n", unwind_into(0));
    fflush(0);
    printf("unwound %d\n", unwind_into(1));
    fflush(0);
    return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
)cpp";

TEST(MsvcSourceEH, ADestructorThrowingDuringUnwindEndsTheProgram) {
  expectTranslatedRunsAsOriginal(
      {ThrowingCleanupFixture,
       {"unwind_into"},
       "~bad 0\nnormal 0\n~bad 1\n",
       "~bad 0\nnormal 0\n~bad 1\nterminated\n",
       3,
       "Wine's runtime runs the throwing destructor's unwind action again "
       "instead of ending the program"});
}

/// An exception a native function throws passes a translated frame that
/// only cleans up, and a translated catch that rethrows it after its own
/// cleanup has run: each object is destroyed once, in order, and the native
/// caller catches what was thrown.
constexpr const char *RelayFixture = R"cpp(
extern "C" int printf(const char *, ...);
extern "C" void exit(int);
struct Noisy {
  int id;
  Noisy(int i);
  ~Noisy();
};
Noisy::Noisy(int i) : id(i) { printf("+%d\n", id); }
Noisy::~Noisy() { printf("-%d\n", id); }
extern "C" __declspec(noinline) void native_throw(int v) {
  Noisy n(100);
  throw v;
}
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) int pass_through(int v) {
  Noisy local(1);
  native_throw(v);
  return 0;
}
extern "C" __declspec(noinline) int relay(int v) {
  Noisy outer(2);
  try {
    native_throw(v);
  } catch (int x) {
    printf("relay caught %d\n", x);
    throw;
  }
  return 0;
}
#else
extern "C" int pass_through(int v);
extern "C" int relay(int v);
#endif
int main() {
  try {
    pass_through(7);
  } catch (int v) {
    printf("main caught %d\n", v);
  }
  try {
    relay(9);
  } catch (int v) {
    printf("main caught %d again\n", v);
  }
  return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
)cpp";

MsvcFixture relayAndRethrow() {
  return {RelayFixture,
          {"pass_through", "relay"},
          "+1\n+100\n-100\n-1\nmain caught 7\n+2\n+100\n-100\nrelay caught 9\n"
          "-2\nmain caught 9 again\n"};
}

TEST(MsvcSourceEH, CleanupsAndARethrowPassTheUnwindAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(relayAndRethrow());
}

TEST(MsvcSourceEH, Arm64RethrowLinksInBothViews) {
  checkClangRoutes(relayAndRethrow(), Machine::Arm64);
}

/// Translated catches of a class a translated function throws: by reference
/// to a base, and by value, which copies the base out of the derived object
/// while the exception is in flight; each object is destroyed once, after
/// its catch.
constexpr const char *CatchFixture = R"cpp(
extern "C" int printf(const char *, ...);
extern "C" void exit(int);
namespace std {
int uncaught_exceptions() noexcept;
}
struct Base {
  int id;
  Base(int i);
  Base(const Base &o);
  virtual ~Base();
};
struct Derived : Base {
  int extra;
  Derived(int i);
  Derived(const Derived &o);
  ~Derived();
};
Base::Base(int i) : id(i) {}
Base::Base(const Base &o) : id(o.id) {
  printf("copy Base %d uncaught=%d\n", id, std::uncaught_exceptions());
}
Base::~Base() { printf("~Base %d\n", id); }
Derived::Derived(int i) : Base(i), extra(i * 10) {}
Derived::Derived(const Derived &o) : Base(o), extra(o.extra) {
  printf("copy Derived\n");
}
Derived::~Derived() { printf("~Derived %d\n", id); }
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) void throw_derived(int v) { throw Derived(v); }
extern "C" __declspec(noinline) int catch_ref(int v) {
  try {
    throw_derived(v);
  } catch (Base &b) {
    printf("ref %d uncaught=%d\n", b.id, std::uncaught_exceptions());
    return b.id;
  }
  return 0;
}
extern "C" __declspec(noinline) int catch_val(int v) {
  try {
    throw_derived(v);
  } catch (Base b) {
    printf("val %d uncaught=%d\n", b.id, std::uncaught_exceptions());
    return b.id + 1;
  }
  return 0;
}
#else
extern "C" void throw_derived(int v);
extern "C" int catch_ref(int v);
extern "C" int catch_val(int v);
#endif
int main() {
  printf("catch_ref = %d\n", catch_ref(5));
  printf("catch_val = %d\n", catch_val(6));
  return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
)cpp";

MsvcFixture classCatches() {
  return {CatchFixture,
          {"throw_derived", "catch_ref", "catch_val"},
          "ref 5 uncaught=0\n~Derived 5\n~Base 5\ncatch_ref = 5\n"
          "copy Base 6 uncaught=1\nval 6 uncaught=0\n~Base 6\n~Derived 6\n"
          "~Base 6\ncatch_val = 7\n",
          "ref 5 uncaught=0\n~Derived 5\n~Base 5\ncatch_ref = 5\n"
          "copy Base 6 uncaught=0\nval 6 uncaught=0\n~Base 6\n~Derived 6\n"
          "~Base 6\ncatch_val = 7\n"};
}

TEST(MsvcSourceEH, ClassCatchesCopyAndDestroyAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(classCatches());
}

TEST(MsvcSourceEH, Arm64ClassCatchesLinkInBothViews) {
  checkClangRoutes(classCatches(), Machine::Arm64);
}

/// A translated function throws a class and a scalar that native catches
/// take: by reference, by value, which copies the base out of what was
/// thrown, and an int past a catch of long.
constexpr const char *ThrowFixture = R"cpp(
extern "C" int printf(const char *, ...);
extern "C" void exit(int);
struct Base {
  int v;
  __declspec(noinline) Base(int v);
  __declspec(noinline) Base(const Base &o);
  __declspec(noinline) virtual ~Base();
};
struct Derived : Base {
  __declspec(noinline) Derived(int v);
  __declspec(noinline) Derived(const Derived &o);
  __declspec(noinline) ~Derived() override;
};
Base::Base(int v) : v(v) {}
Base::Base(const Base &o) : v(o.v + 100) { printf("copy Base %d\n", v); }
Base::~Base() { printf("~Base %d\n", v); }
Derived::Derived(int v) : Base(v) {}
Derived::Derived(const Derived &o) : Base(o) { printf("copy Derived\n"); }
Derived::~Derived() { printf("~Derived %d\n", v); }
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) void translated_throw(int kind) {
  if (kind == 1)
    throw Derived(5);
  throw 7;
}
#else
extern "C" void translated_throw(int kind);
#endif
int main() {
  try {
    translated_throw(1);
  } catch (Base &b) {
    printf("caught Base& %d\n", b.v);
  }
  try {
    translated_throw(1);
  } catch (Base b) {
    printf("caught Base %d\n", b.v);
  }
  try {
    translated_throw(2);
  } catch (long) {
    printf("long?\n");
  } catch (int i) {
    printf("caught int %d\n", i);
  }
  return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
)cpp";

MsvcFixture translatedThrows() {
  return {
      ThrowFixture,
      {"translated_throw"},
      "caught Base& 5\n~Derived 5\n~Base 5\ncopy Base 105\ncaught Base 105\n"
      "~Base 105\n~Derived 5\n~Base 5\ncaught int 7\n"};
}

TEST(MsvcSourceEH, TranslatedThrowsReachNativeCatchesAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(translatedThrows());
}

TEST(MsvcSourceEH, Arm64ThrowsLinkInBothViews) {
  checkClangRoutes(translatedThrows(), Machine::Arm64);
}

/// A catch ladder of a const reference to the derived class, a reference to
/// its base, an int and anything; and a catch block that holds an object and
/// a try of its own, through which a second exception passes or is caught,
/// and which rethrows: each object is destroyed once, as the exception leaves
/// its scope, and each exception reaches the catch that takes it.
constexpr const char *LadderFixture =
    R"cpp(extern "C" int printf(const char *, ...);
extern "C" void exit(int);
struct Noisy {
  int id;
  __declspec(noinline) Noisy(int i);
  __declspec(noinline) ~Noisy();
};
Noisy::Noisy(int i) : id(i) { printf("+%d\n", id); }
Noisy::~Noisy() { printf("-%d\n", id); }
struct Base {
  int v;
  __declspec(noinline) Base(int v);
  __declspec(noinline) Base(const Base &o);
  __declspec(noinline) virtual ~Base();
};
struct Derived : Base {
  __declspec(noinline) Derived(int v);
  __declspec(noinline) Derived(const Derived &o);
  __declspec(noinline) ~Derived() override;
};
struct Other {
  int x;
};
Base::Base(int v) : v(v) {}
Base::Base(const Base &o) : v(o.v) {}
Base::~Base() { printf("~Base %d\n", v); }
Derived::Derived(int v) : Base(v) {}
Derived::Derived(const Derived &o) : Base(o) {}
Derived::~Derived() {}
extern "C" __declspec(noinline) void raise_kind(int kind) {
  switch (kind) {
  case 1:
    throw Derived(1);
  case 2:
    throw Base(2);
  case 3:
    throw 3;
  case 4:
    throw Other{4};
  }
}
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) int ladder(int kind) {
  try {
    Noisy n(10);
    raise_kind(kind);
  } catch (const Derived &d) {
    printf("derived %d\n", d.v);
    return 1;
  } catch (Base &b) {
    printf("base %d\n", b.v);
    return 2;
  } catch (int i) {
    printf("int %d\n", i);
    return 3;
  } catch (...) {
    printf("other\n");
    return 4;
  }
  return 0;
}
extern "C" __declspec(noinline) int nested(int kind) {
  try {
    raise_kind(3);
  } catch (int i) {
    Noisy inside(20);
    try {
      raise_kind(kind);
    } catch (Base &b) {
      printf("nested base %d\n", b.v);
    }
    printf("after nested\n");
    if (kind == 5)
      throw;
    return i + kind;
  }
  return 0;
}
#else
extern "C" int ladder(int kind);
extern "C" int nested(int kind);
#endif
int main() {
  for (int kind = 1; kind <= 5; ++kind)
    printf("ladder(%d) = %d\n", kind, ladder(kind));
  for (int kind = 1; kind <= 5; ++kind) {
    try {
      printf("nested(%d) = %d\n", kind, nested(kind));
    } catch (int i) {
      printf("main int %d\n", i);
    } catch (...) {
      printf("main other\n");
    }
  }
  return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
)cpp";

MsvcFixture catchLadder() {
  return {LadderFixture,
          {"ladder", "nested"},
          "+10\n"
          "-10\n"
          "derived 1\n"
          "~Base 1\n"
          "ladder(1) = 1\n"
          "+10\n"
          "-10\n"
          "base 2\n"
          "~Base 2\n"
          "ladder(2) = 2\n"
          "+10\n"
          "-10\n"
          "int 3\n"
          "ladder(3) = 3\n"
          "+10\n"
          "-10\n"
          "other\n"
          "ladder(4) = 4\n"
          "+10\n"
          "-10\n"
          "ladder(5) = 0\n"
          "+20\n"
          "nested base 1\n"
          "~Base 1\n"
          "after nested\n"
          "-20\n"
          "nested(1) = 4\n"
          "+20\n"
          "nested base 2\n"
          "~Base 2\n"
          "after nested\n"
          "-20\n"
          "nested(2) = 5\n"
          "+20\n"
          "-20\n"
          "main int 3\n"
          "+20\n"
          "-20\n"
          "main other\n"
          "+20\n"
          "after nested\n"
          "-20\n"
          "main int 3\n"};
}

TEST(MsvcSourceEH, ACatchLadderAndCatchBlocksWithStatesRunAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(catchLadder());
}

TEST(MsvcSourceEH, Arm64LocalCatchReturnsToItsEnclosingHandler) {
  checkClangRoutes(catchLadder(), Machine::Arm64);
}

/// The normal cleanup and the local catch both return to the enclosing
/// catch. In the loop one catch resumes before the indexed store, one
/// skips it, and the third can leave the loop altogether.
constexpr const char *ResumeFixture = R"cpp(
extern "C" int printf(const char *, ...);
extern "C" void exit(int);
struct Object {
  int id;
  __declspec(noinline) Object(int i);
  __declspec(noinline) ~Object();
};
Object::Object(int i) : id(i) { printf("+%d\n", id); }
Object::~Object() { printf("-%d\n", id); }
struct Number { int v; };
struct Other { int v; };
extern "C" __declspec(noinline) int raise_value(int i) {
  switch (i) {
  case 1:
  case 2:
    throw Number{i};
  case 3:
  case 9:
    throw i;
  case 4:
    throw Other{i};
  default:
    return i;
  }
}
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) int handled_inside(int first, int second) {
  int total = 0;
  try {
    raise_value(first);
    total += 1;
  } catch (Number &n) {
    total += 10;
    try {
      Object local(60);
      raise_value(second);
      total += 100;
    } catch (int i) {
      total += 1000 * i;
    }
    total += n.v;
  }
  return total;
}
extern "C" __declspec(noinline) int loop(int count, int *seen) {
  int total = 0;
  for (int i = 0; i < count; ++i) {
    try {
      if (i == 7)
        continue;
      total += raise_value(i);
    } catch (int v) {
      total += v * 7;
      if (v == 9)
        break;
    } catch (Number &n) {
      total += n.v * 100;
      continue;
    } catch (...) {
      total += 5;
    }
    seen[i] = total;
  }
  return total;
}
#else
extern "C" int handled_inside(int, int);
extern "C" int loop(int, int *);
#endif
extern "C" void mainCRTStartup() {
  int seen[10] = {};
  int a = handled_inside(1, 0);
  int b = handled_inside(1, 3);
  int c = loop(10, seen);
  printf("%d %d %d %d %d %d %d\n", a, b, c, seen[3], seen[4], seen[8], seen[9]);
  exit(0);
}
)cpp";

TEST(MsvcSourceEH, Arm64CatchesRejoinAfterCleanupOrAtSeparateLoopArms) {
  checkClangRoutes({ResumeFixture,
                    {"handled_inside", "loop"},
                    "+60\n-60\n+60\n-60\n111 3011 408 321 326 345 0\n"},
                   Machine::Arm64);
}

constexpr const char *OuterFixture =
    R"cpp(extern "C" int printf(const char *, ...);
extern "C" void exit(int);
struct Noisy {
  int id;
  __declspec(noinline) Noisy(int i);
  __declspec(noinline) ~Noisy();
};
Noisy::Noisy(int i) : id(i) { printf("+%d\n", id); }
Noisy::~Noisy() { printf("-%d\n", id); }
struct Base {
  int v;
  __declspec(noinline) Base(int v);
  __declspec(noinline) Base(const Base &o);
  __declspec(noinline) virtual ~Base();
};
Base::Base(int v) : v(v) {}
Base::Base(const Base &o) : v(o.v) {}
Base::~Base() { printf("~Base %d\n", v); }
struct Other {
  int x;
};
extern "C" __declspec(noinline) void raise_kind(int kind) {
  switch (kind) {
  case 1:
    throw Base(1);
  case 3:
    throw 3;
  case 4:
    throw Other{4};
  }
}
#ifndef NEVERD_TRANSLATED
extern "C" __declspec(noinline) int outer(int kind) {
  try {
    try {
      raise_kind(3);
    } catch (int i) {
      Noisy inside(30);
      raise_kind(kind);
      printf("inner done %d\n", i);
    }
  } catch (Base &b) {
    printf("outer base %d\n", b.v);
    return 100 + b.v;
  }
  return 0;
}
#else
extern "C" int outer(int kind);
#endif
int main() {
  for (int kind = 0; kind <= 4; kind += 1) {
    if (kind == 2 || kind == 3)
      continue;
    try {
      printf("outer(%d) = %d\n", kind, outer(kind));
    } catch (...) {
      printf("main other\n");
    }
  }
  return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
)cpp";

MsvcFixture outerTry() {
  return {OuterFixture,
          {"outer"},
          "+30\n"
          "inner done 3\n"
          "-30\n"
          "outer(0) = 0\n"
          "+30\n"
          "-30\n"
          "outer base 1\n"
          "~Base 1\n"
          "outer(1) = 101\n"
          "+30\n"
          "-30\n"
          "main other\n"};
}

TEST(MsvcSourceEH, ACatchBlockThrowsToAnOuterTryOfItsFunction) {
  // A throw from a catch block that a try around the catch block takes: the
  // catch block's invoke leaves it to the invoke the catch block runs in,
  // whose continuation is the function's.
  expectTranslatedRunsAsOriginal(outerTry());
}

TEST(MsvcSourceEH, Arm64InnerCatchCanThrowToTheOuterTry) {
  checkClangRoutes(outerTry(), Machine::Arm64);
}

/// Functions whose catch blocks and unwind action use the arguments their
/// caller passed, on the stack and in a register, where it passed them. MSVC
/// compiles them so, and the assembler code lays them out as it does.
constexpr const char *ArgumentFixture =
    R"cpp(extern "C" int printf(const char *, ...);
extern "C" void exit(int);
extern "C" __declspec(noinline) int risky(int Value) {
  if (Value & 1)
    throw Value;
  return Value * 3;
}
extern "C" __declspec(noinline) void note(int Value) {
  printf("noted %d\n", Value);
}
extern "C" int only_in_catch(int A, int B, int C, int D, int E, int F);
extern "C" int changed_in_catch(int A, int B, int C, int D, int E);
extern "C" int noted_on_the_way(int A, int B, int C, int D, int E);
#ifndef NEVERD_TRANSLATED
#if defined(_M_ARM64) || (defined(_MSC_VER) && !defined(__clang__))
extern "C" __declspec(noinline) int only_in_catch(int A, int B, int C, int D,
                                                  int E, int F) {
  int Result;
  try {
    Result = risky(A);
  } catch (int Caught) {
    Result = Caught + C + F;
  }
  return Result;
}
extern "C" __declspec(noinline) int changed_in_catch(int A, int B, int C,
                                                     int D, int E) {
  int Sum = 0;
  while (A > 0) {
    try {
      Sum += risky(A--);
    } catch (int Caught) {
      E += Caught;
    }
  }
  return Sum + E * 100;
}
struct Note {
  int &Value;
  ~Note() { note(Value); }
};
extern "C" __declspec(noinline) int noted_on_the_way(int A, int B, int C,
                                                     int D, int E) {
  Note Last{E};
  return risky(A);
}
#else
__asm__(R"(
	.text
	.def	only_in_catch
	.scl	2
	.type	32
	.endef
	.globl	only_in_catch
	.p2align	4
only_in_catch:
	.seh_proc	only_in_catch
	.seh_handler	__CxxFrameHandler3, @unwind, @except
	movl	%r8d, 0x18(%rsp)
	subq	$0x48, %rsp
	.seh_stackalloc 72
	.seh_endprologue
	movq	$-2, 0x30(%rsp)
.Lonly_try:
	callq	risky
	movl	%eax, 0x20(%rsp)
	nop
.Lonly_end:
.Lonly_after:
	movl	0x20(%rsp), %eax
	addq	$0x48, %rsp
	retq
	.seh_handlerdata
	.long	.Lonly_tables@IMGREL
	.text
	.seh_endproc

	.p2align	4
only_catch:
	.seh_proc	only_catch
	.seh_handler	__CxxFrameHandler3, @unwind, @except
	movq	%rdx, 0x10(%rsp)
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	movl	0x60(%rbp), %eax
	addl	0x28(%rbp), %eax
	addl	0x78(%rbp), %eax
	movl	%eax, 0x20(%rbp)
	leaq	.Lonly_after(%rip), %rax
	addq	$0x20, %rsp
	popq	%rbp
	retq
	.seh_handlerdata
	.long	.Lonly_tables@IMGREL
	.text
	.seh_endproc

	.def	changed_in_catch
	.scl	2
	.type	32
	.endef
	.globl	changed_in_catch
	.p2align	4
changed_in_catch:
	.seh_proc	changed_in_catch
	.seh_handler	__CxxFrameHandler3, @unwind, @except
	movl	%ecx, 0x8(%rsp)
	subq	$0x48, %rsp
	.seh_stackalloc 72
	.seh_endprologue
	movq	$-2, 0x30(%rsp)
	movl	$0, 0x20(%rsp)
.Lchanged_after:
	movl	0x50(%rsp), %ecx
	testl	%ecx, %ecx
	jle	.Lchanged_done
	leal	-1(%rcx), %eax
	movl	%eax, 0x50(%rsp)
.Lchanged_try:
	callq	risky
	addl	%eax, 0x20(%rsp)
	nop
.Lchanged_end:
	jmp	.Lchanged_after
.Lchanged_done:
	imull	$0x64, 0x70(%rsp), %eax
	addl	0x20(%rsp), %eax
	addq	$0x48, %rsp
	retq
	.seh_handlerdata
	.long	.Lchanged_tables@IMGREL
	.text
	.seh_endproc

	.p2align	4
changed_catch:
	.seh_proc	changed_catch
	.seh_handler	__CxxFrameHandler3, @unwind, @except
	movq	%rdx, 0x10(%rsp)
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	movl	0x28(%rbp), %eax
	addl	%eax, 0x70(%rbp)
	leaq	.Lchanged_after(%rip), %rax
	addq	$0x20, %rsp
	popq	%rbp
	retq
	.seh_handlerdata
	.long	.Lchanged_tables@IMGREL
	.text
	.seh_endproc

	.def	noted_on_the_way
	.scl	2
	.type	32
	.endef
	.globl	noted_on_the_way
	.p2align	4
noted_on_the_way:
	.seh_proc	noted_on_the_way
	.seh_handler	__CxxFrameHandler3, @unwind, @except
	subq	$0x38, %rsp
	.seh_stackalloc 56
	.seh_endprologue
	movq	$-2, 0x28(%rsp)
.Lnoted_try:
	callq	risky
	movl	%eax, 0x20(%rsp)
	nop
.Lnoted_end:
	movl	0x60(%rsp), %ecx
	callq	note
	movl	0x20(%rsp), %eax
	addq	$0x38, %rsp
	retq
	.seh_handlerdata
	.long	.Lnoted_tables@IMGREL
	.text
	.seh_endproc

	.p2align	4
noted_unwind:
	.seh_proc	noted_unwind
	movq	%rdx, 0x10(%rsp)
	pushq	%rbp
	.seh_pushreg %rbp
	subq	$0x20, %rsp
	.seh_stackalloc 32
	.seh_endprologue
	movq	%rdx, %rbp
	leaq	0x60(%rbp), %rax
	movl	(%rax), %ecx
	callq	note
	nop
	addq	$0x20, %rsp
	popq	%rbp
	retq
	.seh_endproc

	.section	.xdata,"dr"
	.p2align	2
.Lonly_tables:
	.long	0x19930522, 2, .Lonly_states@IMGREL, 1, .Lonly_tries@IMGREL
	.long	4, .Lonly_ips@IMGREL, 0x30, 0, 1
.Lonly_states:
	.long	-1, 0, -1, 0
.Lonly_tries:
	.long	0, 0, 1, 1, .Lonly_handler@IMGREL
.Lonly_handler:
	.long	0, "??_R0H@8"@IMGREL, 0x28, only_catch@IMGREL, 0x38
.Lonly_ips:
	.long	only_in_catch@IMGREL, -1, .Lonly_try@IMGREL, 0
	.long	.Lonly_end@IMGREL, -1, only_catch@IMGREL, 1
.Lchanged_tables:
	.long	0x19930522, 2, .Lchanged_states@IMGREL, 1, .Lchanged_tries@IMGREL
	.long	4, .Lchanged_ips@IMGREL, 0x30, 0, 1
.Lchanged_states:
	.long	-1, 0, -1, 0
.Lchanged_tries:
	.long	0, 0, 1, 1, .Lchanged_handler@IMGREL
.Lchanged_handler:
	.long	0, "??_R0H@8"@IMGREL, 0x28, changed_catch@IMGREL, 0x38
.Lchanged_ips:
	.long	changed_in_catch@IMGREL, -1, .Lchanged_try@IMGREL, 0
	.long	.Lchanged_end@IMGREL, -1, changed_catch@IMGREL, 1
.Lnoted_tables:
	.long	0x19930522, 1, .Lnoted_states@IMGREL, 0, 0
	.long	3, .Lnoted_ips@IMGREL, 0x28, 0, 1
.Lnoted_states:
	.long	-1, noted_unwind@IMGREL
.Lnoted_ips:
	.long	noted_on_the_way@IMGREL, -1, .Lnoted_try@IMGREL, 0
	.long	.Lnoted_end@IMGREL, -1
	.text
)");
#endif
#endif
int main() {
  printf("only %d", only_in_catch(2, 3, 40, 5, 6, 700));
  printf(" %d\n", only_in_catch(3, 3, 40, 5, 6, 700));
  printf("changed %d\n", changed_in_catch(5, 3, 40, 5, 6));
  printf("passed %d\n", noted_on_the_way(2, 3, 4, 5, 60));
  try {
    printf("passed %d\n", noted_on_the_way(3, 3, 4, 5, 61));
  } catch (int Caught) {
    printf("caught %d\n", Caught);
  }
  return 0;
}
extern "C" void mainCRTStartup() { exit(main()); }
)cpp";

MsvcFixture sharedArguments() {
  return {ArgumentFixture,
          {"only_in_catch", "changed_in_catch", "noted_on_the_way"},
          "only 6 743\n"
          "changed 1518\n"
          "noted 60\n"
          "passed 6\n"
          "noted 61\n"
          "caught 3\n"};
}

TEST(MsvcSourceEH, HandlersShareTheArgumentsOfTheirFunction) {
  // The runtime gives a catch block and an unwind action the frame of their
  // function, above which the caller left its arguments.
  expectTranslatedRunsAsOriginal(sharedArguments());
}

TEST(MsvcSourceEH, Arm64CatchCanResumeInTheLoopThatChangedItsArguments) {
  checkClangRoutes(sharedArguments(), Machine::Arm64);
}

/// The Rust program of the Itanium source tests, as rustc builds it for x64
/// Windows: its panics are Microsoft C++ exceptions, which catch_unwind
/// catches by rust_panic's type descriptor. inner's Noisy drops as the panic
/// passes it, outer's catch_unwind takes it and reads its payload, and a panic
/// of inner alone reaches main's own catch_unwind.
constexpr const char *RustFixture = R"rust(
use std::panic;

#[no_mangle]
#[inline(never)]
pub extern "C" fn noisy_dropped(id: i32) {
    println!("drop {}", id);
}

pub struct Noisy(pub i32);
impl Drop for Noisy {
    #[inline(always)]
    fn drop(&mut self) {
        noisy_dropped(self.0);
    }
}

#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn rust_raise(value: i32) -> i32 {
    if value != 0 {
        panic::panic_any(value);
    }
    value
}

#[cfg(not(translated))]
#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn inner(fail: i32) -> i32 {
    let _a = Noisy(1);
    rust_raise(fail) + 7
}

#[cfg(not(translated))]
#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn outer(fail: i32) -> i32 {
    let _b = Noisy(2);
    match panic::catch_unwind(|| inner(fail)) {
        Ok(v) => v,
        Err(payload) => match payload.downcast::<i32>() {
            Ok(v) => -*v,
            Err(_) => -1000,
        },
    }
}

#[cfg(translated)]
extern "C-unwind" {
    fn inner(fail: i32) -> i32;
    fn outer(fail: i32) -> i32;
}

#[allow(unused_unsafe)]
fn call_outer(v: i32) -> i32 {
    unsafe { outer(v) }
}

#[allow(unused_unsafe)]
fn call_inner(v: i32) -> i32 {
    unsafe { inner(v) }
}

fn main() {
    std::hint::black_box(std::ptr::drop_in_place::<Noisy> as unsafe fn(*mut Noisy));
    std::hint::black_box(
        std::ptr::drop_in_place::<Box<dyn std::any::Any + Send>>
            as unsafe fn(*mut Box<dyn std::any::Any + Send>),
    );
    panic::set_hook(Box::new(|_| println!("hook")));
    {
        let _first = Noisy(0);
    }
    println!("normal = {}", call_outer(0));
    println!("panic = {}", call_outer(3));
    match panic::catch_unwind(|| call_inner(5)) {
        Ok(v) => println!("returned {}", v),
        Err(payload) => match payload.downcast::<i32>() {
            Ok(v) => println!("main caught {}", *v),
            Err(_) => println!("main caught something else"),
        },
    }
}
)rust";

/// Builds the Rust fixture for x64 Windows with the host's rustc and runs
/// both routes' programs natively. Only x64 Windows calls it.
[[maybe_unused]] void expectRustRunsAsOriginal() {
  const std::string Clang = NEVERD_TEST_CLANG;
  // The rustc the environment names, as the source dialect tests take it,
  // else one on PATH.
  std::string Rustc;
  if (const char *FromEnv = std::getenv("NEVERD_TEST_RUSTC"))
    Rustc = FromEnv;
  else if (auto Found = llvm::sys::findProgramByName("rustc"))
    Rustc = *Found;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang) || Rustc.empty())
    GTEST_SKIP() << "needs clang and rustc";
  // rustc takes the first link.exe on PATH, which on a host with Git's tools
  // can be its coreutils link: the one beside cl, which the MSVC developer
  // environment gives, is MSVC's.
  std::vector<std::string> Linker;
  if (const auto CL = llvm::sys::findProgramByName("cl")) {
    llvm::SmallString<256> Link(llvm::sys::path::parent_path(*CL));
    llvm::sys::path::append(Link, "link.exe");
    if (llvm::sys::fs::can_execute(Link))
      Linker = {"-C", "linker=" + Link.str().str()};
  }
  const Scratch Dir("neverd-msvc-source-eh");
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Source = Dir.file("fixture.rs");
  ASSERT_TRUE(writeFile(Source, RustFixture));
  std::string Output;
  LaneSteps Steps;
  Steps.CompileC = [&](const std::vector<std::string> &Options,
                       const std::string &In, const std::string &Object) {
    std::vector<std::string> Args{"--target=x86_64-pc-windows-msvc",
                                  "-fms-extensions"};
    Args.insert(Args.end(), Options.begin(), Options.end());
    Args.insert(Args.end(), {"-c", In, "-o", Object});
    const int Status = run(Clang, Args, Dir, Output);
    EXPECT_EQ(Status, 0) << Output;
    return Status;
  };
  // rustc links the rest of the program, built to declare the translated
  // functions only, with the objects it is given.
  Steps.Link = [&](const std::vector<std::string> &Objects,
                   const std::string &Image, std::string &Printed) {
    std::vector<std::string> Args{"-C",   "opt-level=2", "--cfg", "translated",
                                  Source, "-o",          Image};
    Args.insert(Args.end(), Linker.begin(), Linker.end());
    for (const std::string &Object : Objects)
      Args.insert(Args.end(), {"-C", "link-arg=" + Object});
    return run(Rustc, Args, Dir, Printed);
  };
  Steps.Run = [&](const std::string &Image, std::string &Printed) {
    const int Status = run(Image, {}, Dir, Printed);
    Printed = withoutCarriageReturns(Printed);
    return Status;
  };
  const std::string Original = Dir.file("original.exe");
  std::vector<std::string> Build{"-C",   "opt-level=2", "-g",
                                 Source, "-o",          Original};
  Build.insert(Build.end(), Linker.begin(), Linker.end());
  Build.insert(Build.end(),
               {"-C", "link-arg=/PDB:" + Dir.file("original.pdb")});
  ASSERT_EQ(run(Rustc, Build, Dir, Output), 0) << Output;
  const auto Capture = keepFailedOriginal(Dir, "Rust-O2");
  const std::string Expected =
      "drop 0\ndrop 1\ndrop 2\nnormal = 7\nhook\ndrop 1\ndrop 2\n"
      "panic = -3\nhook\ndrop 1\nmain caught 5\n";
  std::string Want;
  ASSERT_EQ(Steps.Run(Original, Want), 0) << Want;
  ASSERT_EQ(Want, Expected);
  expectRoutesRunAsOriginal({RustFixture, {"inner", "outer"}, Expected}, Dir,
                            Original, {}, Want, Steps);
}

TEST(MsvcSourceEH, ARustPanicUnwindsAsTheOriginalDoes) {
#if defined(_WIN32) && defined(_M_X64)
  expectRustRunsAsOriginal();
#else
  GTEST_SKIP() << "builds Rust for x64 Windows on an x64 Windows host";
#endif
}

} // namespace
