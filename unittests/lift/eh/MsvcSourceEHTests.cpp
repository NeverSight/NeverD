//===- MsvcSourceEHTests.cpp - Microsoft C++ exceptions as runnable C ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// C++ fixtures built for Windows with Microsoft C++ exceptions
/// (__CxxFrameHandler3), part of which NeverD translates to HighC and to
/// LLVM C: the program built from that C, NeverD's support library
/// (neverd_eh_msvc) and the rest of the fixture must print what the original
/// prints. The lane
/// cross-builds with clang and lld-link, against import libraries of the C and
/// C++ runtime DLLs Windows and Wine export, and runs the programs under Wine.
/// Closed PE32 handlers are also tested as host C, without a Windows runtime.
//===----------------------------------------------------------------------===//

#include "../core/SourceCallExecution.h"
#include "gtest/gtest.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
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

/// A scratch directory removed with its files.
struct Scratch {
  llvm::SmallString<128> Path;
  Scratch() {
    if (llvm::sys::fs::createUniqueDirectory("neverd-msvc-source-eh", Path))
      Path.clear();
  }
  ~Scratch() {
    if (!Path.empty())
      (void)llvm::sys::fs::remove_directories(Path);
  }
  std::string file(llvm::StringRef Name) const {
    llvm::SmallString<128> File(Path);
    llvm::sys::path::append(File, Name);
    return File.str().str();
  }
};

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

bool writeFile(const std::string &Path, llvm::StringRef Text) {
  std::error_code EC;
  llvm::raw_fd_ostream OS(Path, EC);
  if (EC)
    return false;
  OS << Text;
  return true;
}

/// Runs \p Program with \p Args; its exit status, with what it printed in
/// \p Output.
int run(llvm::StringRef Program, const std::vector<std::string> &Args,
        const Scratch &Dir, std::string &Output) {
  const std::string Captured = Dir.file("output.txt");
  (void)llvm::sys::fs::remove(Captured);
  std::vector<llvm::StringRef> Argv{Program};
  for (const std::string &Arg : Args)
    Argv.push_back(Arg);
  std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, llvm::StringRef(Captured), llvm::StringRef(Captured)};
  std::string Error;
  const int Status = llvm::sys::ExecuteAndWait(Program, Argv, std::nullopt,
                                               Redirects, 240, 0, &Error);
  Output = Error;
  if (auto Buffer = llvm::MemoryBuffer::getFile(Captured))
    Output += (*Buffer)->getBuffer().str();
  return Status;
}

/// \p Source without its comments: the exception flow must be code.
std::string withoutComments(const std::string &Source) {
  return std::regex_replace(
      std::regex_replace(Source, std::regex(R"(/\*[\s\S]*?\*/)"), " "),
      std::regex(R"(//[^\n]*)"), "");
}

/// The tools the lane builds and runs with.
struct Lane {
  std::string Clang, Link, Env, Wine;
};

std::string findClangTool(llvm::StringRef Clang, llvm::StringRef Name) {
  llvm::SmallString<256> Real;
  if (llvm::sys::fs::real_path(Clang, Real))
    Real = Clang;
  const llvm::StringRef Beside = llvm::sys::path::parent_path(Real);
  if (auto Tool = llvm::sys::findProgramByName(Name, {Beside}))
    return *Tool;
  if (auto Tool = llvm::sys::findProgramByName(Name))
    return *Tool;
  return {};
}

/// The lane's tools: clang, the lld-link beside it or on the path, and Wine.
std::optional<Lane> findLane(std::string &Missing) {
  Lane Tools;
  Tools.Clang = NEVERD_TEST_CLANG;
  if (Tools.Clang.empty() || !llvm::sys::fs::can_execute(Tools.Clang)) {
    Missing = "no host clang";
    return std::nullopt;
  }
  Tools.Link = findClangTool(Tools.Clang, "lld-link");
  auto Env = llvm::sys::findProgramByName("env");
  auto Wine = llvm::sys::findProgramByName("wine64");
  if (!Wine)
    Wine = llvm::sys::findProgramByName("wine");
  if (Tools.Link.empty() || !Env || !Wine) {
    Missing = Tools.Link.empty() ? "no lld-link" : !Wine ? "no Wine" : "no env";
    return std::nullopt;
  }
  Tools.Env = *Env;
  Tools.Wine = *Wine;
  return Tools;
}

// This image has one observable cleanup and a separate rethrow. At /Od
// Clang writes the outgoing words into a fixed area. At /O2 the incoming
// argument can stay in EAX across installation of the registration record.
TEST(MsvcSourceEH, ClosedWin32HandlersRunInPlainC) {
  const std::string Clang = NEVERD_TEST_CLANG;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang))
    GTEST_SKIP() << "no host clang";
  const auto Link = findClangTool(Clang, "lld-link");
  const auto DLLTool = findClangTool(Clang, "llvm-dlltool");
  if (Link.empty() || DLLTool.empty())
    GTEST_SKIP() << "PE32 fixture needs lld-link and llvm-dlltool";
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  ASSERT_TRUE(writeFile(Dir.file("input.cpp"), R"cpp(
struct Error {
  unsigned value;
  explicit Error(unsigned value) : value(value) {}
};
extern "C" volatile unsigned sum;
volatile unsigned sum;
struct Guard {
  unsigned value;
  __declspec(noinline) ~Guard() { sum += value; }
};
extern "C" __declspec(noinline) unsigned toy(unsigned flag) {
  sum = 0;
  try {
    Guard g{5};
    if (flag == 23)
      throw Error(27);
    return 99;
  } catch (const Error &error) {
    return error.value;
  }
}
extern "C" __declspec(noinline) unsigned again(void) {
  try {
    try { throw Error(33); }
    catch (const Error &) { throw; }
  } catch (const Error &error) {
    return error.value;
  }
}
)cpp"));
  ASSERT_TRUE(writeFile(Dir.file("runtime.def"),
                        "LIBRARY vcruntime140.dll\nEXPORTS\n"
                        "_CxxThrowException@8\n__CxxFrameHandler3\n"
                        "??_7type_info@@6B@\n"));
  std::string Out;
  ASSERT_EQ(run(DLLTool,
                {"-m", "i386", "-k", "-d", Dir.file("runtime.def"), "-l",
                 Dir.file("runtime.lib")},
                Dir, Out),
            0)
      << Out;
  for (const std::string Opt : {"/Od", "/O2"}) {
    SCOPED_TRACE(Opt);
    ASSERT_EQ(run(Clang,
                  {"--driver-mode=cl", "--target=i686-pc-windows-msvc",
                   "/nologo", "/c", "/EHsc", "/GS-", "/GR", "/Zl", Opt,
                   Dir.file("input.cpp"), "/Fo" + Dir.file("input.obj")},
                  Dir, Out),
              0)
        << Out;
    ASSERT_EQ(run(Link,
                  {"/nologo", "/machine:x86", "/nodefaultlib", "/entry:toy",
                   "/export:toy", "/export:again", "/export:sum,data",
                   "/subsystem:console", Dir.file("input.obj"),
                   Dir.file("runtime.lib"), "/out:" + Dir.file("input.exe")},
                  Dir, Out),
              0)
        << Out;
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      ASSERT_EQ(
          run(NEVERD_BINARY,
              {"decompile", "--no-debug", LLVM ? "--llvm" : "--language=c",
               Dir.file("input.exe"), "-o", Dir.file("output.c")},
              Dir, Out),
          0)
          << Out;
      auto File = llvm::MemoryBuffer::getFile(Dir.file("output.c"));
      ASSERT_TRUE(File);
      const auto Text = (*File)->getBuffer();
      // Keep both definitions intact apart from binding the image's one
      // counter to host storage. No Windows code runs in this test.
      std::string Source = "#include <stdint.h>\nstatic uint32_t counter;\n";
      for (llvm::StringRef Name : {" toy(", " again("}) {
        auto Lines = Text;
        while (!Lines.empty()) {
          const auto [Line, Rest] = Lines.split('\n');
          if (Line.contains(Name) && Line.ends_with(" {"))
            break;
          Lines = Rest;
        }
        const auto End = Lines.find("\n}\n");
        ASSERT_NE(End, llvm::StringRef::npos) << Name.str();
        Source += Lines.take_front(End + 3).str();
      }
      const auto Word = Source.find("volatile uint32_t *eh_word = ");
      ASSERT_NE(Word, std::string::npos) << Source;
      const auto End = Source.find(';', Word);
      ASSERT_NE(End, std::string::npos);
      Source.replace(Word, End - Word, "volatile uint32_t *eh_word = &counter");
      Source += R"c(
int main(void) {
    if (toy(23) != 27 || counter != 5) return 1;
    if (toy(24) != 99 || counter != 5) return 2;
    return again() != 33;
}
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(Source, {Level});
    }
  }
}

/// The routines the fixtures and the support library import, by the DLL
/// Windows and Wine export them from.
constexpr const char *Imports[][2] = {
    {"crt.def", "LIBRARY msvcrt.dll\nEXPORTS\nprintf\nputs\nexit\nabort\n"
                "malloc\nfree\nmemcpy\nmemset\nfflush\n"},
    {"vcruntime.def", "LIBRARY vcruntime140.dll\nEXPORTS\n__CxxFrameHandler3\n"
                      "_CxxThrowException\n__processing_throw\n"
                      "__std_terminate\n__std_type_info_destroy_list\n"
                      "__C_specific_handler\n"},
    {"msvcp.def",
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

/// The C library headers translated C includes, declaring what it calls.
constexpr const char *Headers[][2] = {
    {"stdio.h", "int printf(const char *, ...);\nint puts(const char *);\n"},
    {"stdlib.h", "void abort(void);\nvoid exit(int);\n"
                 "void *malloc(unsigned long long);\nvoid free(void *);\n"},
    {"string.h", "void *memcpy(void *, const void *, unsigned long long);\n"
                 "void *memset(void *, int, unsigned long long);\n"},
    // What clang's mm_malloc.h, which its x86 intrinsic headers include,
    // calls on Windows.
    {"malloc.h",
     "void *_aligned_malloc(unsigned long long, unsigned long long);\n"
     "void _aligned_free(void *);\n"},
    // The jmp_buf clang's intrin.h declares _setjmp with.
    {"setjmp.h", "typedef struct { unsigned long long Part[2]; } "
                 "neverd_jmp_buf_part;\n"
                 "typedef neverd_jmp_buf_part jmp_buf[16];\n"},
};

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
  /// What it prints built by cl and run with the Microsoft runtime where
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
/// as link.exe (`unresolved external symbol sym referenced in`, a decorated
/// name in parentheses after its undecorated one) and lld-link (`undefined
/// symbol: sym`) report them. link.exe spells a symbol the PDB names alone
/// as that name, spaces and all: Rust's local drop glue
/// `core::ptr::drop_in_place<alloc::boxed::Box<dyn$<...>,...> >`, which no
/// object of the rest of the program defines and only its own C supplies.
std::vector<std::string> undefinedSymbols(const std::string &LinkOutput) {
  static const std::regex Undefined(
      R"re(unresolved external symbol (?:"[^"]*" \(([^\s()"]+)\)|(\S(?:[^\r\n]*?\S)?)) referenced|undefined symbol: ([^\s]+))re");
  std::vector<std::string> Symbols;
  for (std::sregex_iterator It(LinkOutput.begin(), LinkOutput.end(), Undefined),
       End;
       It != End; ++It)
    Symbols.push_back((*It)[1].matched   ? (*It)[1].str()
                      : (*It)[2].matched ? (*It)[2].str()
                                         : (*It)[3].str());
  return Symbols;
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
      if (llvm::is_contained(F.Functions, Function))
        EXPECT_TRUE(llvm::StringRef(Translated)
                        .contains("/* neverd.support: neverd_eh_msvc.c "
                                  "neverd_eh_msvc.h neverd_eh_msvc_x86_64.S "))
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
    const std::string Trampoline =
        Dir.file(Route + "neverd_eh_msvc_x86_64.obj");
    std::vector<std::string> SupportOptions = Steps.COptions;
    SupportOptions.insert(SupportOptions.end(), {"-O2", "-I", Support});
    ASSERT_EQ(Steps.CompileC(SupportOptions, Support + "/neverd_eh_msvc.c",
                             FrameHandler),
              0);
    ASSERT_EQ(
        Steps.CompileC({}, Support + "/neverd_eh_msvc_x86_64.S", Trampoline),
        0);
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

/// A Windows program writes its stdout in text mode: lines end in CR LF.
std::string withoutCarriageReturns(const std::string &Printed) {
  std::string Lines;
  for (size_t I = 0; I < Printed.size(); ++I)
    if (Printed[I] != '\r' || I + 1 == Printed.size() || Printed[I + 1] != '\n')
      Lines += Printed[I];
  return Lines;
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
  Scratch Dir;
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
  std::string Missing;
  const std::optional<Lane> Tools = findLane(Missing);
  if (!Tools)
    GTEST_SKIP() << Missing;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Include = Dir.file("include");
  ASSERT_FALSE(llvm::sys::fs::create_directories(Include));
  for (const auto &[Name, Text] : Headers)
    ASSERT_TRUE(writeFile(Include + "/" + Name, Text));
  std::vector<std::string> Libraries;
  std::string Output;
  for (const auto &[Name, Text] : Imports) {
    const std::string Def = Dir.file(Name);
    ASSERT_TRUE(writeFile(Def, Text));
    const std::string Library = Def.substr(0, Def.size() - 4) + ".lib";
    ASSERT_EQ(run(Tools->Link,
                  {"/lib", "/def:" + Def, "/machine:x64", "/out:" + Library},
                  Dir, Output),
              0)
        << Output;
    Libraries.push_back(Library);
  }
  const std::string Source = Dir.file("fixture.cpp");
  const std::string ShimSource = Dir.file("shims.cpp");
  ASSERT_TRUE(writeFile(Source, F.Source));
  ASSERT_TRUE(writeFile(ShimSource, Shims));
  const std::vector<std::string> Target{"--target=x86_64-pc-windows-msvc",
                                        "-fms-extensions"};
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
  Steps.CompileC = Compile;
  Steps.Link = [&](const std::vector<std::string> &Objects,
                   const std::string &Image, std::string &Printed) {
    const int Status = Link(Objects, Image, false);
    Printed = Output;
    return Status;
  };
  // A program that crashes ends at once rather than wait in winedbg.
  Steps.Run = [&](const std::string &Image, std::string &Printed) {
    const int Status =
        run(Tools->Env,
            {"WINEDEBUG=-all",
             "WINEDLLOVERRIDES=winedbg.exe=d;vcruntime140,msvcp140=b",
             Tools->Wine, Image},
            Dir, Printed);
    Printed = withoutCarriageReturns(Printed);
    return Status;
  };
  Steps.COptions = {"-isystem", Include, "-DNEVERD_EH_MSVC_WINE_BUILTIN_CRT"};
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
    std::string Want = F.Expected;
    if (!F.WineDiffers) {
      ASSERT_EQ(Steps.Run(Original, Want), F.Status) << Want;
      ASSERT_EQ(Want, F.Expected);
    }
    std::vector<std::string> RestOptions = Options;
    RestOptions.push_back("-DNEVERD_TRANSLATED");
    const std::string Rest = Dir.file("rest.obj");
    ASSERT_EQ(Compile(RestOptions, Source, Rest), 0);
    expectRoutesRunAsOriginal(F, Dir, Original, {Rest, Shim}, Want, Steps);
  }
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

TEST(MsvcSourceEH, AScalarCatchRunsAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(
      {ScalarFixture,
       {"exception_demo"},
       "cleanup\nnormal = 0\ncleanup\ncaught 42\nexception = 42\n"});
}

/// A destructor that throws while an exception unwinds its frame ends the
/// program, as the runtime's unwind ends it (__FrameUnwindFilter): the
/// translated frame's unwind action, run by the support library, throws
/// out of it.
constexpr const char *ThrowingCleanupFixture = R"cpp(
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
       {},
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

TEST(MsvcSourceEH, CleanupsAndARethrowPassTheUnwindAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(
      {RelayFixture,
       {"pass_through", "relay"},
       "+1\n+100\n-100\n-1\nmain caught 7\n+2\n+100\n-100\nrelay caught 9\n"
       "-2\nmain caught 9 again\n"});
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

TEST(MsvcSourceEH, ClassCatchesCopyAndDestroyAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(
      {CatchFixture,
       {"throw_derived", "catch_ref", "catch_val"},
       "ref 5 uncaught=0\n~Derived 5\n~Base 5\ncatch_ref = 5\n"
       "copy Base 6 uncaught=1\nval 6 uncaught=0\n~Base 6\n~Derived 6\n"
       "~Base 6\ncatch_val = 7\n",
       "ref 5 uncaught=0\n~Derived 5\n~Base 5\ncatch_ref = 5\n"
       "copy Base 6 uncaught=0\nval 6 uncaught=0\n~Base 6\n~Derived 6\n"
       "~Base 6\ncatch_val = 7\n"});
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

TEST(MsvcSourceEH, TranslatedThrowsReachNativeCatchesAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(
      {ThrowFixture,
       {"translated_throw"},
       "caught Base& 5\n~Derived 5\n~Base 5\ncopy Base 105\ncaught Base 105\n"
       "~Base 105\n~Derived 5\n~Base 5\ncaught int 7\n"});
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

TEST(MsvcSourceEH, ACatchLadderAndCatchBlocksWithStatesRunAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal({LadderFixture,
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
                                  "main int 3\n"});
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

TEST(MsvcSourceEH, ACatchBlockThrowsToAnOuterTryOfItsFunction) {
  // A throw from a catch block that a try around the catch block takes: the
  // catch block's invoke leaves it to the invoke the catch block runs in,
  // whose continuation is the function's.
  expectTranslatedRunsAsOriginal({OuterFixture,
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
                                  "main other\n"});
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
  Scratch Dir;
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
