//===- MsvcSourceEHTests.cpp - Microsoft C++ exceptions as runnable C ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// C++ fixtures built for x64 Windows with Microsoft C++ exceptions
/// (__CxxFrameHandler3), part of which NeverD translates to HighC: the
/// program built from that C, NeverD's support library (neverd_eh_msvc) and
/// the rest of the fixture must print what the original prints. The lane
/// cross-builds with clang and lld-link, against import libraries of the C and
/// C++ runtime DLLs Windows and Wine export, and runs the programs under Wine.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <optional>
#include <regex>
#include <string>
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

/// The lane's tools: clang, the lld-link beside it or on the path, and Wine.
std::optional<Lane> findLane(std::string &Missing) {
  Lane Tools;
  Tools.Clang = NEVERD_TEST_CLANG;
  if (Tools.Clang.empty() || !llvm::sys::fs::can_execute(Tools.Clang)) {
    Missing = "no host clang";
    return std::nullopt;
  }
  llvm::SmallString<256> Real;
  if (llvm::sys::fs::real_path(Tools.Clang, Real))
    Real = Tools.Clang;
  const llvm::StringRef Beside = llvm::sys::path::parent_path(Real);
  if (auto Link = llvm::sys::findProgramByName("lld-link", {Beside}))
    Tools.Link = *Link;
  else if (auto OnPath = llvm::sys::findProgramByName("lld-link"))
    Tools.Link = *OnPath;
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

/// The routines the fixtures and the support library import, by the DLL
/// Windows and Wine export them from.
constexpr const char *Imports[][2] = {
    {"crt.def", "LIBRARY msvcrt.dll\nEXPORTS\nprintf\nputs\nexit\nabort\n"
                "malloc\nfree\nmemcpy\nmemset\n"},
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

/// A C++ program part of which is translated: \p Source, built with
/// NEVERD_TRANSLATED defined, declares \p Functions only.
struct MsvcFixture {
  const char *Source = nullptr;
  std::vector<std::string> Functions;
  /// What the original prints, exiting 0.
  std::string Expected;
};

/// Builds \p F's fixture at -O0 and -O2, translates its functions to HighC
/// and runs the program built from that C, the support library the CLI
/// writes and the rest of the fixture: it must print what the original prints
/// and end as it ends.
void expectTranslatedRunsAsOriginal(const MsvcFixture &F) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "runs x64 Windows programs under Wine on x86-64 Linux";
#else
  std::string Missing;
  const std::optional<Lane> Tools = findLane(Missing);
  if (!Tools)
    GTEST_SKIP() << Missing;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Support = Dir.file("support");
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
    return run(Tools->Clang, Args, Dir, Output);
  };
  auto Link = [&](std::vector<std::string> Objects, const std::string &Image,
                  bool Debug) {
    std::vector<std::string> Args{"-nologo", "-entry:mainCRTStartup",
                                  "-subsystem:console", "-out:" + Image};
    if (Debug)
      Args.insert(Args.end(), {"-debug", "-pdb:" + Image + ".pdb"});
    Args.insert(Args.end(), Objects.begin(), Objects.end());
    Args.insert(Args.end(), Libraries.begin(), Libraries.end());
    return run(Tools->Link, Args, Dir, Output);
  };
  // A Windows program writes its stdout in text mode: lines end in CR LF.
  auto Run = [&](const std::string &Image, std::string &Printed) {
    // A program that crashes ends at once rather than wait in winedbg.
    const int Status = run(Tools->Env,
                           {"WINEDEBUG=-all", "WINEDLLOVERRIDES=winedbg.exe=d",
                            Tools->Wine, Image},
                           Dir, Printed);
    std::string Lines;
    for (size_t I = 0; I < Printed.size(); ++I)
      if (Printed[I] != '\r' || I + 1 == Printed.size() ||
          Printed[I + 1] != '\n')
        Lines += Printed[I];
    Printed = std::move(Lines);
    return Status;
  };
  const std::string Shim = Dir.file("shims.obj");
  std::vector<std::string> ShimArgs = Cxx;
  ShimArgs.push_back("-O1");
  ASSERT_EQ(Compile(ShimArgs, ShimSource, Shim), 0) << Output;

  for (const char *Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level);
    // The original, and what it prints.
    std::vector<std::string> Options = Cxx;
    Options.push_back(Level);
    const std::string Whole = Dir.file("original.obj");
    ASSERT_EQ(Compile(Options, Source, Whole), 0) << Output;
    const std::string Original = Dir.file("original.exe");
    ASSERT_EQ(Link({Whole, Shim}, Original, true), 0) << Output;
    std::string Want;
    ASSERT_EQ(Run(Original, Want), 0) << Want;
    ASSERT_EQ(Want, F.Expected);

    // Each function, as HighC with the support library it names.
    std::vector<std::string> Objects;
    for (size_t I = 0; I < F.Functions.size(); ++I) {
      SCOPED_TRACE(F.Functions[I]);
      const std::string C = Dir.file("f" + std::to_string(I) + ".c");
      ASSERT_EQ(run(NEVERD_BINARY,
                    {"decompile", "--func", F.Functions[I], "--support-dir",
                     Support, "--language=c", "-o", C, Original},
                    Dir, Output),
                0)
          << Output;
      auto Text = llvm::MemoryBuffer::getFile(C);
      ASSERT_TRUE(static_cast<bool>(Text));
      EXPECT_TRUE(llvm::StringRef((*Text)->getBuffer())
                      .contains("/* neverd.support: neverd_eh_msvc.c "
                                "neverd_eh_msvc.h neverd_eh_msvc_x86_64.S "))
          << (*Text)->getBuffer().str();
      // The C, compiled without its comments.
      const std::string Code = Dir.file("f" + std::to_string(I) + "_code.c");
      ASSERT_TRUE(writeFile(Code, withoutComments((*Text)->getBuffer().str())));
      const std::string Object = Dir.file("f" + std::to_string(I) + ".obj");
      ASSERT_EQ(Compile({"-O1", "-isystem", Include, "-I", Support,
                         "-Wno-everything"},
                        Code, Object),
                0)
          << Output;
      Objects.push_back(Object);
    }
    const std::string FrameHandler = Dir.file("neverd_eh_msvc.obj");
    const std::string Trampoline = Dir.file("neverd_eh_msvc_x86_64.obj");
    ASSERT_EQ(Compile({"-O2", "-I", Support}, Support + "/neverd_eh_msvc.c",
                      FrameHandler),
              0)
        << Output;
    ASSERT_EQ(Compile({}, Support + "/neverd_eh_msvc_x86_64.S", Trampoline), 0)
        << Output;
    std::vector<std::string> RestOptions = Options;
    RestOptions.push_back("-DNEVERD_TRANSLATED");
    const std::string Rest = Dir.file("rest.obj");
    ASSERT_EQ(Compile(RestOptions, Source, Rest), 0) << Output;
    Objects.insert(Objects.end(), {Rest, Shim, FrameHandler, Trampoline});
    const std::string Program = Dir.file("translated.exe");
    ASSERT_EQ(Link(Objects, Program, false), 0) << Output;
    std::string Actual;
    EXPECT_EQ(Run(Program, Actual), 0) << Actual;
    EXPECT_EQ(Actual, Want);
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

} // namespace
