//===- GoSourceEHTests.cpp - Go defer, panic and recover as C -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Builds a Go program with the host's Go toolchain, translates the functions
/// of it that defer, panic and recover to HighC and to LLVM C, and runs that
/// C from a C main that prints what the program's main prints, linked with
/// the support library's Go routines and the original image's storage: the
/// two must print the same. Every function the translated C calls is
/// translated too, as the link names them; a call of the Go runtime the
/// support library does not stand for fails the test. Runs on x86-64 and
/// arm64 Linux, macOS and Windows, each with its own image format. Skips
/// without go or clang, and elsewhere.
//===----------------------------------------------------------------------===//

#include "OriginalImageStorage.h"
#include "gtest/gtest.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <vector>

using namespace neverd::test;

namespace {

struct Scratch {
  llvm::SmallString<128> Path;
  Scratch() {
    if (llvm::sys::fs::createUniqueDirectory("neverd-go-source-eh", Path))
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

TEST(OriginalImageStorage, PackedRelocationsRebaseGoStringDataOnly) {
  // The Android linker uses the Android section number for the same RELR
  // stream. A string's first word is a pointer, its second word a length.
  using ELF = llvm::object::ELF64LE;
  ELF::Ehdr Header{};
  std::memcpy(Header.e_ident, llvm::ELF::ElfMagic, 4);
  Header.e_ident[llvm::ELF::EI_CLASS] = llvm::ELF::ELFCLASS64;
  Header.e_ident[llvm::ELF::EI_DATA] = llvm::ELF::ELFDATA2LSB;
  Header.e_ident[llvm::ELF::EI_VERSION] = llvm::ELF::EV_CURRENT;
  Header.e_type = llvm::ELF::ET_DYN;
  Header.e_machine = llvm::ELF::EM_X86_64;
  Header.e_version = llvm::ELF::EV_CURRENT;
  Header.e_ehsize = sizeof(Header);
  Header.e_shoff = sizeof(Header);
  Header.e_shentsize = sizeof(ELF::Shdr);
  Header.e_shnum = 2;
  ELF::Shdr Relr{};
  Relr.sh_flags = llvm::ELF::SHF_ALLOC;
  Relr.sh_offset = sizeof(Header) + 2 * sizeof(ELF::Shdr);
  Relr.sh_entsize = sizeof(ELF::Relr);
  Relr.sh_size = 2 * sizeof(ELF::Relr);
  std::string Bytes(64, '\0');
  llvm::support::endian::write64le(Bytes.data(), 32);
  llvm::support::endian::write64le(Bytes.data() + 8, 7);
  llvm::support::endian::write64le(Bytes.data() + 16, 40);
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  const auto Image = Dir.file("packed.elf");
  for (auto Type : {llvm::ELF::SHT_RELR, llvm::ELF::SHT_ANDROID_RELR}) {
    SCOPED_TRACE(Type);
    Relr.sh_type = Type;
    std::string File(Relr.sh_offset + Relr.sh_size, '\0');
    std::memcpy(File.data(), &Header, sizeof(Header));
    std::memcpy(File.data() + sizeof(Header) + sizeof(ELF::Shdr), &Relr,
                sizeof(Relr));
    // A direct slot at 0 followed by a bitmap for slot 16, skipping 8.
    llvm::support::endian::write64le(File.data() + Relr.sh_offset + 8, 5);
    ASSERT_TRUE(writeFile(Image, File));
    const auto Slots = originalImagePointers(Image, 0, Bytes.size(), Bytes);
    ASSERT_TRUE(Slots);
    const std::vector<std::pair<uint64_t, uint64_t>> Expected{{0, 32},
                                                              {16, 40}};
    EXPECT_EQ(*Slots, Expected);
  }
}

/// What this host's executables end in.
#if defined(_WIN32)
constexpr const char *ExecutableSuffix = ".exe";
#else
constexpr const char *ExecutableSuffix = "";
#endif

/// What a C name's symbol begins with in this host's objects: Mach-O's with
/// an underscore, which the image's symbols carry too.
#if defined(__APPLE__)
constexpr llvm::StringLiteral SymbolPrefix = "_";
#else
constexpr llvm::StringLiteral SymbolPrefix = "";
#endif

/// Runs \p Program with \p Args in \p Dir's environment: its exit status,
/// with what it printed in \p Output.
int run(
    llvm::StringRef Program, const std::vector<std::string> &Args,
    const Scratch &Dir, std::string &Output,
    std::optional<llvm::ArrayRef<llvm::StringRef>> Environment = std::nullopt) {
  const std::string Captured = Dir.file("output.txt");
  (void)llvm::sys::fs::remove(Captured);
  std::vector<llvm::StringRef> Argv{Program};
  for (const std::string &Arg : Args)
    Argv.push_back(Arg);
  std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, llvm::StringRef(Captured), llvm::StringRef(Captured)};
  std::string Error;
  const int Status = llvm::sys::ExecuteAndWait(Program, Argv, Environment,
                                               Redirects, 600, 0, &Error);
  Output = Error;
  // A Windows C program writes its stdout in text mode, its lines ending in
  // CR LF, where Go's end in LF.
  if (auto Buffer = llvm::MemoryBuffer::getFile(Captured))
    for (const char *At = (*Buffer)->getBufferStart(),
                    *End = (*Buffer)->getBufferEnd();
         At != End; ++At)
      if (*At != '\r' || At + 1 == End || At[1] != '\n')
        Output += *At;
  return Status;
}

/// \p Source without its comments: the defer, panic and recover flow must
/// be code.
std::string withoutComments(const std::string &Source) {
  return std::regex_replace(
      std::regex_replace(Source, std::regex(R"(/\*[\s\S]*?\*/)"), " "),
      std::regex(R"(//[^\n]*)"), "");
}

/// A Go program, and what a C main that calls its translated functions
/// prints instead of its own main.
struct GoFixture {
  const char *Source = nullptr;
  std::vector<std::string> Functions;
  const char *Driver = nullptr;
  /// The function the version-sensitive fixture calls with a nil panic on
  /// Go 1.20 and a non-nil panic on later releases.
  const char *PanicFunction = nullptr;
  /// A mixed-result declaration whose register count is ambiguous without
  /// DWARF.
  const char *AmbiguousWithoutDWARF = nullptr;
};

/// Recovers a panic in place, rewrites named results in deferred calls,
/// registers deferred calls in a loop and past the open-coded limit,
/// recovers two frames down, panics while a panic unwinds, recovers only in
/// the deferred call itself, and through a compiler wrapper; takes the
/// recovered value apart by its type; ends a
/// goroutine with Goexit, whose deferred calls run and recover nothing;
/// recovers in two goroutines at once, each its own panics; and, run with an
/// argument, panics with nothing to recover it.
constexpr const char *DeferFixture = R"go(package main

import (
	"fmt"
	"os"
	"runtime"
)

//go:noinline
func recoverInPlace(boom bool) (result int) {
	defer func() {
		if v := recover(); v != nil {
			result = -1
		}
	}()
	if boom {
		panic("recoverInPlace")
	}
	return 1
}

//go:noinline
func namedResultRewrite(seed int) (result int) {
	defer func() { result *= 3 }()
	defer func() { result += 7 }()
	return seed
}

//go:noinline
func heapDefersInLoop(n int) (result int) {
	for i := 0; i < n; i++ {
		defer func(k int) { result = result*10 + k }(i)
	}
	return 0
}

//go:noinline
func overThreshold(seed int) (result int) {
	defer func() { result = result*2 + 1 }()
	defer func() { result = result*2 + 0 }()
	defer func() { result = result*2 + 1 }()
	defer func() { result = result*2 + 1 }()
	defer func() { result = result*2 + 0 }()
	defer func() { result = result*2 + 0 }()
	defer func() { result = result*2 + 1 }()
	defer func() { result = result*2 + 0 }()
	defer func() { result = result*2 + 1 }()
	return seed
}

//go:noinline
func deepest(boom bool) int {
	if boom {
		panic("deepest")
	}
	return 1
}

//go:noinline
func middle(boom bool) int { return deepest(boom) + 2 }

//go:noinline
func outer(boom bool) int { return middle(boom) + 1 }

//go:noinline
func catchDeep(boom bool) (value int) {
	defer func() {
		if recover() != nil {
			value = -value - 100
		}
	}()
	value = 5
	value = outer(boom)
	return
}

//go:noinline
func panicDuringDefer() (caught bool) {
	defer func() { caught = recover() != nil }()
	defer func() { panic("raised while unwinding") }()
	panic("original")
}

//go:noinline
func helperRecover() bool { return recover() != nil }

//go:noinline
func indirectRecover() (seen int) {
	defer func() {
		if recover() != nil {
			seen += 10
		}
	}()
	defer func() {
		if helperRecover() {
			seen += 1
		}
	}()
	panic("indirect")
}

//go:noinline
func recoverInto(p *int, tag int) {
	if recover() != nil {
		*p = tag
	}
}

//go:noinline
func viaWrapper(tag int) (result int) {
	defer recoverInto(&result, tag)
	panic("wrapped")
}

type failure struct{ code int }

//go:noinline
func recoverValue(n int) (code int) {
	defer func() {
		if r := recover(); r != nil {
			if f, ok := r.(*failure); ok {
				code = f.code
			} else {
				code = -1
			}
		}
	}()
	if n > 0 {
		panic(&failure{n * 10})
	}
	return 0
}

//go:noinline
func goexitWithDefer(p *int) {
	defer func() {
		if recover() == nil {
			*p += 7
		}
	}()
	defer func() { *p += 30 }()
	runtime.Goexit()
}

//go:noinline
func catchLoop(n int) (sum int) {
	for i := 0; i < n; i++ {
		sum += catchDeep(i%3 == 0)
	}
	return sum
}

//go:noinline
func crash(code int) int {
	defer func() { code++ }()
	panic("unrecovered")
}

func main() {
	if len(os.Args) > 1 {
		crash(1)
	}
	fmt.Println("recoverInPlace(true) =", recoverInPlace(true))
	fmt.Println("recoverInPlace(false) =", recoverInPlace(false))
	fmt.Println("namedResultRewrite(5) =", namedResultRewrite(5))
	fmt.Println("heapDefersInLoop(4) =", heapDefersInLoop(4))
	fmt.Println("overThreshold(3) =", overThreshold(3))
	fmt.Println("catchDeep(true) =", catchDeep(true))
	fmt.Println("catchDeep(false) =", catchDeep(false))
	fmt.Println("panicDuringDefer() =", panicDuringDefer())
	fmt.Println("indirectRecover() =", indirectRecover())
	fmt.Println("viaWrapper(9) =", viaWrapper(9))
	fmt.Println("recoverValue(4) =", recoverValue(4))
	fmt.Println("recoverValue(0) =", recoverValue(0))
	var g int
	done := make(chan struct{})
	go func() {
		defer close(done)
		goexitWithDefer(&g)
	}()
	<-done
	fmt.Println("goexitWithDefer =", g)
	results := make(chan int)
	for k := 0; k < 2; k++ {
		go func() { results <- catchLoop(3000) }()
	}
	a, b := <-results, <-results
	fmt.Println("catchLoop(3000) twice at once =", a, b)
}
)go";

constexpr const char *DeferDriver = R"c(#include <stdint.h>
#include <stdio.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN 1
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#endif

/* The image's symbols, as Mach-O spells them with an underscore. */
#if defined(__APPLE__)
#define GO(name) __asm__("_" name)
#else
#define GO(name) __asm__(name)
#endif

uint64_t main_recoverInPlace(uint32_t) GO("main.recoverInPlace");
uint64_t main_namedResultRewrite(uint64_t) GO("main.namedResultRewrite");
uint64_t main_heapDefersInLoop(uint64_t) GO("main.heapDefersInLoop");
uint64_t main_overThreshold(uint64_t) GO("main.overThreshold");
uint64_t main_catchDeep(uint32_t) GO("main.catchDeep");
uint32_t main_panicDuringDefer(void) GO("main.panicDuringDefer");
uint64_t main_indirectRecover(void) GO("main.indirectRecover");
uint64_t main_viaWrapper(uint64_t) GO("main.viaWrapper");
uint64_t main_recoverValue(uint64_t) GO("main.recoverValue");
void main_goexitWithDefer(int64_t *) GO("main.goexitWithDefer");
uint64_t main_catchLoop(uint64_t) GO("main.catchLoop");
uint64_t main_crash(uint64_t) GO("main.crash");

/* Threads stand for the goroutines the original starts: each has its own
   goroutine state in the support library. */
static int64_t goexit_value;
static void goexit_body(void *arg) { (void)arg; main_goexitWithDefer(&goexit_value); }
static void loop_body(void *arg) { *(int64_t *)arg = (int64_t)main_catchLoop(3000); }
#if defined(_WIN32)
typedef HANDLE thread;
static unsigned __stdcall goexit_entry(void *arg) { goexit_body(arg); return 0; }
static unsigned __stdcall loop_entry(void *arg) { loop_body(arg); return 0; }
static thread start(unsigned(__stdcall *entry)(void *), void *arg) {
  return (HANDLE)_beginthreadex(NULL, 0, entry, arg, 0, NULL);
}
static void join(thread t) {
  WaitForSingleObject(t, INFINITE);
  CloseHandle(t);
}
#else
typedef pthread_t thread;
static void *goexit_entry(void *arg) { goexit_body(arg); return NULL; }
static void *loop_entry(void *arg) { loop_body(arg); return NULL; }
static thread start(void *(*entry)(void *), void *arg) {
  pthread_t t;
  pthread_create(&t, NULL, entry, arg);
  return t;
}
static void join(thread t) { pthread_join(t, NULL); }
#endif

static long long word(uint64_t value) { return (long long)(int64_t)value; }
static const char *truth(uint32_t value) {
  return (value & 0xff) ? "true" : "false";
}

int main(int argc, char **argv) {
  (void)argv;
  /* Unbuffered, so what main printed is out before a panic ends the
     program. The Microsoft C runtime takes _IOLBF as _IOFBF and refuses a
     size below 2 through the invalid parameter handler, which ends the
     program at once. */
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc > 1)
    main_crash(1);
  printf("recoverInPlace(true) = %lld\n", word(main_recoverInPlace(1)));
  printf("recoverInPlace(false) = %lld\n", word(main_recoverInPlace(0)));
  printf("namedResultRewrite(5) = %lld\n", word(main_namedResultRewrite(5)));
  printf("heapDefersInLoop(4) = %lld\n", word(main_heapDefersInLoop(4)));
  printf("overThreshold(3) = %lld\n", word(main_overThreshold(3)));
  printf("catchDeep(true) = %lld\n", word(main_catchDeep(1)));
  printf("catchDeep(false) = %lld\n", word(main_catchDeep(0)));
  printf("panicDuringDefer() = %s\n", truth(main_panicDuringDefer()));
  printf("indirectRecover() = %lld\n", word(main_indirectRecover()));
  printf("viaWrapper(9) = %lld\n", word(main_viaWrapper(9)));
  printf("recoverValue(4) = %lld\n", word(main_recoverValue(4)));
  printf("recoverValue(0) = %lld\n", word(main_recoverValue(0)));
  thread goexit = start(goexit_entry, NULL);
  join(goexit);
  printf("goexitWithDefer = %lld\n", (long long)goexit_value);
  int64_t sums[2];
  thread loops[2] = {start(loop_entry, &sums[0]), start(loop_entry, &sums[1])};
  join(loops[0]);
  join(loops[1]);
  printf("catchLoop(3000) twice at once = %lld %lld\n", (long long)sums[0],
         (long long)sums[1]);
  return 0;
}
)c";

/// Whether this host builds, translates and runs the programs, with the Go
/// toolchain \p Go found: one of the hosts above, clang, and the go command
/// the environment names for this test (NEVERD_TEST_GO_EH), as a lane pins
/// the release it qualifies, else the one it names for the source tests
/// (NEVERD_TEST_GO), else one on PATH.
bool runsHere(std::string &Go, std::string &Why) {
#if !((defined(__linux__) || defined(__APPLE__) || defined(_WIN32)) &&         \
      (defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) ||       \
       defined(_M_ARM64)))
  Why = "the Go lowering runs translated Go on x86-64 and arm64 Linux, "
        "macOS, and Windows";
  return false;
#else
  const std::string Clang = NEVERD_TEST_CLANG;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang)) {
    Why = "no host clang";
    return false;
  }
  for (const char *Variable : {"NEVERD_TEST_GO_EH", "NEVERD_TEST_GO"})
    if (const char *FromEnv = std::getenv(Variable)) {
      Go = FromEnv;
      if (!llvm::sys::fs::can_execute(Go)) {
        Why = std::string(Variable) + " names no program";
        return false;
      }
      return true;
    }
  auto Found = llvm::sys::findProgramByName("go");
  if (!Found) {
    Why = "no host Go toolchain";
    return false;
  }
  Go = *Found;
  return true;
#endif
}

/// The C views a fixture runs through.
enum class View { HighC, LLVMC };

/// The program \p F, built with the compiler flags \p GoFlags, translated to
/// \p Into: builds the original, translates its asked functions and those
/// the link reports undefined, and runs the C main against them at \p Level.
/// What each printed goes to \p Want and \p Got.
void translateAndRun(const GoFixture &F, llvm::StringRef GoFlags, View Into,
                     const char *Level, std::string &Want, std::string &Got) {
  std::string Go, Why;
  if (!runsHere(Go, Why))
    GTEST_SKIP() << Why;
  const std::string Clang = NEVERD_TEST_CLANG;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  ASSERT_TRUE(writeFile(Dir.file("main.go"), F.Source));
  const std::string Original =
      Dir.file(std::string("original") + ExecutableSuffix);
  std::string Output;
  // The toolchain builds from the scratch directory with its own caches, in
  // what of the host's environment it needs.
  const std::string Cache = Dir.file("gocache"), Path = Dir.file("gopath");
  std::vector<std::string> Variables;
  for (const char *Name :
       {"PATH", "HOME", "TMPDIR", "TEMP", "TMP", "SystemRoot", "USERPROFILE",
        "LOCALAPPDATA", "APPDATA", "PATHEXT", "ComSpec"})
    if (const char *Value = std::getenv(Name))
      Variables.push_back(std::string(Name) + "=" + Value);
  Variables.push_back("GOCACHE=" + Cache);
  Variables.push_back("GOPATH=" + Path);
  Variables.push_back("GOFLAGS=-mod=mod");
  Variables.push_back("GOTOOLCHAIN=local");
  Variables.push_back("CGO_ENABLED=0");
  std::vector<llvm::StringRef> Environment(Variables.begin(), Variables.end());
  std::vector<std::string> Build = {"build", "-C", Dir.Path.str().str(),
                                    "-trimpath"};
#if defined(__linux__) && defined(__aarch64__)
  // The linked C executable needs one 64 KiB ELF header page below the
  // fixed-address image copy. Keep that page above Linux's low-address guard.
  Build.push_back("-ldflags=-T=0x21000");
#endif
  if (!GoFlags.empty())
    Build.insert(Build.end(), {"-gcflags", GoFlags.str()});
  Build.insert(Build.end(), {"-o", Original, "."});
  // The release the lane qualifies, with each result.
  std::string Release;
  ASSERT_EQ(run(Go, {"version"}, Dir, Release, Environment), 0) << Release;
  Release = llvm::StringRef(Release).trim().str();
  SCOPED_TRACE(Release);
  testing::Test::RecordProperty("GoToolchain", Release);
  // The module states the language the release builds, Go 1.22's at most:
  // a release builds no module of a later one. `go build -C` is Go 1.20's.
  std::smatch Version;
  ASSERT_TRUE(std::regex_search(Release, Version, std::regex(R"(go1\.(\d+))")))
      << Release;
  const int Minor = std::stoi(Version[1].str());
  if (Minor < 20)
    GTEST_SKIP() << Release << " has no go build -C";
  ASSERT_TRUE(writeFile(Dir.file("go.mod"),
                        "module fixture\n\ngo 1." +
                            std::to_string(std::min(Minor, 22)) + "\n"));
  ASSERT_EQ(run(Go, Build, Dir, Output, Environment), 0) << Output;
  if (F.AmbiguousWithoutDWARF) {
    const std::string Stripped = Dir.file("without-dwarf");
    ASSERT_EQ(run(Go,
                  {"build", "-C", Dir.Path.str().str(), "-ldflags=-w", "-o",
                   Stripped, "."},
                  Dir, Output, Environment),
              0)
        << Output;
    std::vector<std::string> Args = {"decompile", "--func",
                                     F.AmbiguousWithoutDWARF, "--language=c"};
    if (Into == View::LLVMC)
      Args.push_back("--llvm");
    Args.insert(Args.end(), {"-o", Dir.file("without-dwarf.c"), Stripped});
    EXPECT_NE(run(NEVERD_BINARY, Args, Dir, Output), 0);
    EXPECT_NE(Output.find("requires an authenticated register-return layout"),
              std::string::npos)
        << Output;
  }
  const bool LegacyNilPanic = F.PanicFunction && Minor < 21;
  std::vector<std::string> RunArguments;
  if (LegacyNilPanic)
    RunArguments.emplace_back("nil");
  ASSERT_EQ(run(Original, RunArguments, Dir, Want), 0) << Want;
  if (F.PanicFunction)
    EXPECT_EQ(Want, LegacyNilPanic ? "16\n" : "20\n");

  const std::string Support = Dir.file("support");
  std::set<std::string> Translated;
  std::vector<std::string> Objects;
  std::map<std::string, std::pair<uint64_t, uint64_t>> Images;
  unsigned Count = 0;
  const auto Translate = [&](const std::string &Function) {
    SCOPED_TRACE(Function);
    const std::string Stem = "f" + std::to_string(Count++);
    const std::string C = Dir.file(Stem + ".c");
    std::vector<std::string> Arguments = {"decompile", "--func", Function};
    if (Into == View::LLVMC)
      Arguments.push_back("--llvm");
    Arguments.insert(Arguments.end(), {"--language=c", "--support-dir", Support,
                                       "-o", C, Original});
    ASSERT_EQ(run(NEVERD_BINARY, Arguments, Dir, Output), 0) << Output;
    auto Text = llvm::MemoryBuffer::getFile(C);
    ASSERT_TRUE(static_cast<bool>(Text));
    const std::string Source = (*Text)->getBuffer().str();
    EXPECT_EQ(Source.find("neverd.analysis-only"), std::string::npos) << Source;
    if (F.PanicFunction && Function == F.PanicFunction)
      EXPECT_NE(Source.find(LegacyNilPanic ? "    neverd_go_panic_legacy("
                                           : "    neverd_go_panic("),
                std::string::npos)
          << Source;
    // The C takes the C calling convention, where Go code calls the original
    // by Go's: the unit says a native Go caller needs a wrapper.
    EXPECT_NE(Source.find("/* neverd.callable: c ("), std::string::npos)
        << Source;
    static const std::regex Storage(
        R"re(/\* neverd\.image: 0x([0-9A-Fa-f]+) \(original loaded image storage\) \*/\s*(?:_Alignas\(\d+\)\s*)?extern uint8_t (\w+)\[(\d+)\])re");
    for (std::sregex_iterator It(Source.begin(), Source.end(), Storage), End;
         It != End; ++It) {
      auto &[Base, Size] = Images[(*It)[2]];
      Base = std::stoull((*It)[1].str(), nullptr, 16);
      Size = std::max<uint64_t>(Size, std::stoull((*It)[3].str()));
      // Both views name it as its provider defines it.
      EXPECT_EQ((*It)[2].str(), "unk_" + llvm::utohexstr(Base)) << Source;
    }
    // Compiled without its comments, as C11.
    const std::string Stripped = Dir.file(Stem + "_code.c");
    ASSERT_TRUE(writeFile(Stripped, withoutComments(Source)));
    const std::string Object = Dir.file(Stem + ".o");
    ASSERT_EQ(run(Clang,
                  {"-std=c11", Level, "-fno-strict-aliasing", "-w", "-c",
                   Stripped, "-o", Object},
                  Dir, Output),
              0)
        << Output << Source;
    Objects.push_back(Object);
  };
  for (const std::string &Function : F.Functions) {
    Translated.insert(Function);
    Translate(Function);
    if (testing::Test::HasFatalFailure())
      return;
  }
  const std::string Driver = Dir.file("driver.c");
  ASSERT_TRUE(writeFile(Driver, F.Driver));
  const std::string Program =
      Dir.file(std::string("translated") + ExecutableSuffix);
  // GNU ld's `undefined reference to `sym'`, ld64's `"sym", referenced
  // from:`, lld's and lld-link's `undefined symbol: sym`, and link.exe's
  // `unresolved external symbol sym`.
  static const std::regex Undefined(
      "undefined reference to `([^']+)'|\"([^\"]+)\", referenced from:|"
      "undefined symbol: ([^\\s]+)|unresolved external symbol ([^\\s]+)");
  int Linked = -1;
  for (unsigned Round = 0; Round < 8 && Linked != 0; ++Round) {
    std::vector<std::string> Storage;
    // The storage that sits at the image's own address, and the end above
    // which the program's own code goes instead.
    std::vector<std::pair<uint64_t, uint64_t>> Placed;
    for (const auto &[Name, Extent] : Images) {
      const auto Bytes =
          originalImageBytes(Original, Extent.first, Extent.second);
      ASSERT_TRUE(Bytes.has_value()) << Name;
      const std::string Raw = Dir.file(Name + ".bin");
      ASSERT_TRUE(writeFile(Raw, *Bytes));
      const std::string Assembly = Dir.file(Name + "_image.S");
      // The storage's provider owns its relocation: the image's own
      // addresses in it must address the storage, as a recovered panic's
      // string does its bytes. A constructor stores each one again from the
      // image's records; an image with none, an ELF executable, has the
      // storage at its address instead (Placed), which the link keeps free.
      // Writable bytes, as aligned as a page, which the declaration may ask
      // of the image's base.
      const auto Pointers =
          originalImagePointers(Original, Extent.first, Extent.second, *Bytes);
#if defined(__APPLE__)
      const std::string Section = "__DATA,__data";
#elif defined(_WIN32)
      const std::string Section = ".data";
#else
      const std::string Section =
          Pointers ? ".data" : ".neverd_image,\"aw\",@progbits";
      if (!Pointers)
        Placed.emplace_back(Extent.first, Extent.first + Extent.second);
#endif
      if (Pointers) {
        const std::string Relocation = Dir.file(Name + "_relocate.c");
        ASSERT_TRUE(
            writeFile(Relocation, originalImageRelocation(Name, *Pointers)));
        const std::string RelocationObject = Dir.file(Name + "_relocate.o");
        ASSERT_EQ(
            run(Clang, {"-c", Relocation, "-o", RelocationObject}, Dir, Output),
            0)
            << Output;
        Storage.push_back(RelocationObject);
      }
      const std::string Label = SymbolPrefix.str() + Name;
      // The assembler reads a backslash in a string as an escape, and
      // Windows takes forward slashes too.
      std::string Included = Raw;
      std::replace(Included.begin(), Included.end(), '\\', '/');
      ASSERT_TRUE(writeFile(Assembly, ".section " + Section + "\n.globl " +
                                          Label + "\n.p2align 12\n" + Label +
                                          ":\n.incbin \"" + Included + "\"\n"));
      const std::string Object = Dir.file(Name + "_image.o");
      ASSERT_EQ(run(Clang, {"-c", Assembly, "-o", Object}, Dir, Output), 0)
          << Output;
      Storage.push_back(Object);
    }
    std::vector<std::string> Link = {Level, Driver};
    Link.insert(Link.end(), Objects.begin(), Objects.end());
    Link.insert(Link.end(), Storage.begin(), Storage.end());
    Link.insert(Link.end(), {"-I", Support, Support + "/neverd_go.c"});
#if !defined(_WIN32)
    Link.push_back("-pthread");
#endif
    // A placed storage keeps its address, and the program's segments start
    // above it.
    uint64_t Above = 0;
    for (const auto &[Begin, End] : Placed) {
      Link.push_back("-Wl,--section-start=.neverd_image=0x" +
                     llvm::utohexstr(Begin));
      Above = std::max(Above, End);
    }
    if (!Placed.empty())
      Link.insert(Link.end(),
                  {"-no-pie", "-Wl,-Ttext-segment=0x" +
                                  llvm::utohexstr(llvm::alignTo(
                                      Above + 0x1000000, 0x1000000))});
    Link.insert(Link.end(), {"-o", Program});
    Linked = run(Clang, Link, Dir, Output);
    if (Linked == 0)
      break;
    std::set<std::string> Missing;
    for (std::sregex_iterator It(Output.begin(), Output.end(), Undefined), End;
         It != End; ++It)
      for (size_t Group = 1; Group < It->size(); ++Group)
        if ((*It)[Group].matched) {
          // The function's name, as the image's symbol is named on the
          // command line, without Mach-O's underscore.
          const std::string Reported = (*It)[Group].str();
          llvm::StringRef Symbol = Reported;
          Symbol.consume_front(SymbolPrefix);
          Missing.insert(Symbol.str());
        }
    ASSERT_FALSE(Missing.empty()) << Output;
    for (const std::string &Symbol : Missing) {
      // The Go runtime is the support library's to stand for.
      ASSERT_FALSE(llvm::StringRef(Symbol).starts_with("runtime."))
          << Symbol << " has no support routine\n"
          << Output;
      if (!Translated.insert(Symbol).second)
        continue;
      Translate(Symbol);
      if (testing::Test::HasFatalFailure())
        return;
    }
  }
  ASSERT_EQ(Linked, 0) << Output;
  EXPECT_EQ(run(Program, RunArguments, Dir, Got), 0) << Got;
  // A panic nothing recovers ends the process with status 2 after its
  // message, the first line each prints when run with an argument; the
  // runtime's goroutine trace follows only the original's.
  std::string WantFatal, GotFatal;
  const int WantStatus = run(Original, {"crash"}, Dir, WantFatal);
  const int GotStatus = run(Program, {"crash"}, Dir, GotFatal);
  const auto FirstLine = [](const std::string &Text) {
    return Text.substr(0, Text.find('\n'));
  };
  Want +=
      "exit " + std::to_string(WantStatus) + ": " + FirstLine(WantFatal) + "\n";
  Got +=
      "exit " + std::to_string(GotStatus) + ": " + FirstLine(GotFatal) + "\n";
}

TEST(GoSourceEH, RuntimeThrowDoesNotRunDefersOrRecover) {
  // Call the same runtime entry the image uses on a fatal error. If it
  // unwinds like a panic, the deferred function replaces the diagnostic
  // whether recover sees a value or not.
  constexpr const char *FatalFixture = R"go(package main

import (
	"os"
	_ "unsafe"
)

//go:linkname runtimeThrow runtime.throw
func runtimeThrow(message string)

//go:noinline
func terminate(code int) int {
	if code == 0 {
		return 7
	}
	defer func() {
		if recover() == nil {
			panic("unexpected cleanup")
		}
		panic("unexpected recovery")
	}()
	runtimeThrow("terminal control")
	return 9
}

func main() {
	if len(os.Args) > 1 {
		terminate(1)
	}
	println(terminate(0))
}
)go";
  constexpr const char *FatalDriver = R"c(#include <stdint.h>
#include <stdio.h>
#if defined(__APPLE__)
#define GO(name) __asm__("_" name)
#else
#define GO(name) __asm__(name)
#endif
int64_t terminate_go(int64_t) GO("main.terminate");
int main(int argc, char **argv) {
  if (argc > 1)
    terminate_go(1);
  printf("%lld\n", (long long)terminate_go(0));
  return 0;
}
)c";
  const GoFixture F{FatalFixture, {"main.terminate"}, FatalDriver};
  for (const View Into : {View::HighC, View::LLVMC})
    for (const char *Level : {"-O0", "-O2"}) {
      SCOPED_TRACE(Into == View::HighC ? "HighC" : "LLVM C");
      SCOPED_TRACE(Level);
      std::string Want, Got;
      translateAndRun(F, "", Into, Level, Want, Got);
      if (testing::Test::IsSkipped() || testing::Test::HasFatalFailure())
        return;
      EXPECT_EQ(Want, "7\nexit 2: fatal error: terminal control\n");
      EXPECT_EQ(Got, Want);
    }
}

TEST(GoSourceEH, ThePinnedRuntimeDeterminesTheRecoveredPanicValue) {
  constexpr const char *Source = R"go(package main

import "os"

//go:noinline
func raise(useNil bool) {
	if useNil {
		panic(nil)
	}
	panic("non-nil")
}

//go:noinline
func catch(seed int, useNil bool) (n int) {
	n = seed
	defer func() { n *= 2 }()
	defer func() {
		if recover() == nil {
			n += 3
		} else {
			n += 5
		}
	}()
	if seed > 0 {
		raise(useNil)
	}
	return
}

func main() {
	if len(os.Args) > 1 && os.Args[1] == "crash" {
		raise(false)
	}
	println(catch(5, len(os.Args) > 1 && os.Args[1] == "nil"))
}
)go";
  constexpr const char *Driver = R"c(#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if defined(__APPLE__)
#define GO(name) __asm__("_" name)
#else
#define GO(name) __asm__(name)
#endif
void raise_panic(uint32_t) GO("main.raise");
int64_t catch_panic(int64_t, uint32_t) GO("main.catch");
int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "crash"))
    raise_panic(0);
  printf("%lld\n", (long long)catch_panic(5, argc > 1 && !strcmp(argv[1], "nil")));
  return 0;
}
)c";
  const GoFixture F{Source, {"main.raise", "main.catch"}, Driver, "main.raise"};
  for (const View Into : {View::HighC, View::LLVMC}) {
    SCOPED_TRACE(Into == View::HighC ? "HighC" : "LLVM C");
    std::string Want, Got;
    translateAndRun(F, "", Into, "-O2", Want, Got);
    if (testing::Test::IsSkipped() || testing::Test::HasFatalFailure())
      return;
    EXPECT_EQ(Got, Want);
  }
}

#if defined(__linux__) && defined(__x86_64__)
TEST(GoSourceEH, RegisterAndStackResultsReachTheirCaller) {
  constexpr const char *Source = R"go(package main

type Words [11]uintptr
type Layout [23]uintptr

//go:noinline
func frames(input *uintptr) (w Words, more bool) {
	for i := range w { w[i] = *input + uintptr(i+1) }
	return w, *input != 0
}

//go:noinline
func layout(a, b *uintptr) (*uintptr, *uintptr, Layout) {
	var x Layout
	for i := range x { x[i] = *a + *b + uintptr(3*i+1) }
	return a, b, x
}

//go:noinline
func observe(input uintptr) uintptr {
	other := input + 17
	r, ok := frames(&input)
	p, q, x := layout(&input, &other)
	if p != &input || q != &other || ok != (input != 0) { panic("wrong registers") }
	var sum uintptr
	for i, word := range r {
		if word != input + uintptr(i+1) { panic("wrong frame result") }
		sum += word
	}
	for i, word := range x {
		if word != input + other + uintptr(3*i+1) { panic("wrong layout result") }
		sum += word
	}
	return sum
}
func main() { println(observe(0), observe(3), observe(19)) }
)go";
  constexpr const char *Driver = R"c(#include <inttypes.h>
#include <stdio.h>
extern uint64_t observe(uint64_t) __asm__("main.observe");
int main(void) {
  printf("%" PRIu64 " %" PRIu64 " %" PRIu64 "\n", observe(0), observe(3), observe(19));
  return 0;
}
)c";
  const GoFixture F{Source,
                    {"main.observe", "main.frames", "main.layout"},
                    Driver,
                    nullptr,
                    "main.layout"};
  for (const View Into : {View::HighC, View::LLVMC}) {
    SCOPED_TRACE(Into == View::HighC ? "HighC" : "LLVM C");
    std::string Want, Got;
    translateAndRun(F, "", Into, "-O2", Want, Got);
    if (testing::Test::IsSkipped() || testing::Test::HasFatalFailure())
      return;
    EXPECT_EQ(Want, "1239 1410 2322\nexit 0: 1239 1410 2322\n");
    EXPECT_EQ(Got, Want);
  }
}
#endif

#if defined(__linux__) && defined(__x86_64__)
/// A function translated alone returns every result its DWARF gives a
/// register, integer and floating, where no caller in its run reads them: a
/// recovered panic's error beside its count, a flag beside a value, and
/// floats around an integer, which the C caller reads as the record Go's
/// registers hold. The DWARF of x86-64 ELF images states them
/// (resolveGoRegisterResults).
TEST(GoSourceEH, EveryResultReachesACallerOutsideTheRun) {
  constexpr const char *Source = R"go(package main

import (
	"errors"
	"fmt"
)

var errNegative = errors.New("negative")

//go:noinline
func split(n int) (q int, err error) {
	defer func() {
		if recover() != nil {
			q, err = -1, errNegative
		}
	}()
	if n < 0 {
		panic("negative")
	}
	return n / 2, nil
}

//go:noinline
func pair(n int) (int, bool) {
	if n < 0 {
		return -n, false
	}
	return n, true
}

//go:noinline
func floats(n int) (float64, int, float32) {
	return float64(n) / 4, n * 3, float32(n) / 2
}

func main() {
	q, err := split(9)
	fmt.Println(q, err == nil)
	q, err = split(-3)
	fmt.Println(q, err == nil)
	a, ok := pair(-7)
	fmt.Println(a, ok)
	x, y, z := floats(6)
	fmt.Println(x, y, z)
}
)go";
  constexpr const char *Driver = R"c(#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
/* Go's integer results first, then its floating ones, as C records. */
typedef struct { int64_t q; uint64_t tab, data; } split_results;
typedef struct { int64_t n; uint8_t ok; } pair_results;
typedef struct { int64_t y; double x; float z; } floats_results;
extern split_results split(int64_t) __asm__("main.split");
extern pair_results pair(int64_t) __asm__("main.pair");
extern floats_results floats(int64_t) __asm__("main.floats");
int main(void) {
  split_results s = split(9);
  printf("%" PRId64 " %s\n", s.q, s.tab ? "false" : "true");
  s = split(-3);
  printf("%" PRId64 " %s\n", s.q, s.tab ? "false" : "true");
  pair_results p = pair(-7);
  printf("%" PRId64 " %s\n", p.n, p.ok ? "true" : "false");
  floats_results f = floats(6);
  printf("%g %" PRId64 " %g\n", f.x, f.y, (double)f.z);
  return 0;
}
)c";
  const GoFixture F{Source, {"main.split", "main.pair", "main.floats"}, Driver};
  for (const View Into : {View::HighC, View::LLVMC}) {
    SCOPED_TRACE(Into == View::HighC ? "HighC" : "LLVM C");
    std::string Want, Got;
    translateAndRun(F, "", Into, "-O2", Want, Got);
    if (testing::Test::IsSkipped() || testing::Test::HasFatalFailure())
      return;
    EXPECT_EQ(Want, "4 true\n-1 false\n7 false\n1.5 18 3\nexit 0: 4 true\n");
    EXPECT_EQ(Got, Want);
  }
}
#endif

TEST(GoSourceEH, DeferredCallsPanicsAndRecoversRunAsTheOriginalDoes) {
  const GoFixture F{DeferFixture,
                    {"main.recoverInPlace", "main.namedResultRewrite",
                     "main.heapDefersInLoop", "main.overThreshold",
                     "main.catchDeep", "main.panicDuringDefer",
                     "main.indirectRecover", "main.viaWrapper",
                     "main.recoverValue", "main.goexitWithDefer",
                     "main.catchLoop", "main.crash"},
                    DeferDriver};
  // Optimized, with open-coded deferred calls, and as `-N -l` builds it,
  // registering every deferred call and keeping every value in the frame.
  for (const char *GoFlags : {"", "all=-N -l"})
    for (const View Into : {View::HighC, View::LLVMC})
      for (const char *Level : {"-O0", "-O2"}) {
        SCOPED_TRACE(*GoFlags ? "unoptimized Go" : "optimized Go");
        SCOPED_TRACE(Into == View::HighC ? "HighC" : "LLVM C");
        SCOPED_TRACE(Level);
        std::string Want, Got;
        translateAndRun(F, GoFlags, Into, Level, Want, Got);
        if (testing::Test::IsSkipped() || testing::Test::HasFatalFailure())
          return;
        EXPECT_EQ(Got, Want);
      }
}

TEST(GoSourceEH, StackABITargetsSayWhyTheirFlowStaysReadable) {
  // Go keeps its stack-based ABI on i386 and 32-bit ARM, for which the
  // support library states no runtime: each function that defers, panics or
  // recovers keeps its readable form in both views, marked analysis-only
  // with the reason, where it would otherwise call the runtime's entries as
  // C that runs no such flow.
  std::string Go, Why;
  if (!runsHere(Go, Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  ASSERT_TRUE(writeFile(Dir.file("main.go"), DeferFixture));
  std::string Output, Release;
  ASSERT_EQ(run(Go, {"version"}, Dir, Release), 0) << Release;
  std::smatch Version;
  ASSERT_TRUE(std::regex_search(Release, Version, std::regex(R"(go1\.(\d+))")))
      << Release;
  const int Minor = std::stoi(Version[1].str());
  if (Minor < 20)
    GTEST_SKIP() << Release << " has no go build -C";
  ASSERT_TRUE(writeFile(Dir.file("go.mod"),
                        "module fixture\n\ngo 1." +
                            std::to_string(std::min(Minor, 22)) + "\n"));
  const std::string Expected =
      "neverd.analysis-only: recovered Go defer, panic and recover as "
      "readable C; Go defer, panic and recover have no C form: the support "
      "library states them for Go's register-based internal ABI on x86-64 "
      "and arm64 only, not for the stack-based ABI this image's Go code uses";
  for (const char *Arch : {"386", "arm"}) {
    SCOPED_TRACE(Arch);
    std::vector<std::string> Variables;
    for (const char *Name :
         {"PATH", "HOME", "TMPDIR", "TEMP", "TMP", "SystemRoot", "USERPROFILE",
          "LOCALAPPDATA", "APPDATA", "PATHEXT", "ComSpec"})
      if (const char *Value = std::getenv(Name))
        Variables.push_back(std::string(Name) + "=" + Value);
    Variables.push_back("GOCACHE=" + Dir.file("gocache"));
    Variables.push_back("GOPATH=" + Dir.file("gopath"));
    Variables.push_back("GOFLAGS=-mod=mod");
    Variables.push_back("GOTOOLCHAIN=local");
    Variables.push_back("CGO_ENABLED=0");
    Variables.push_back("GOOS=linux");
    Variables.push_back(std::string("GOARCH=") + Arch);
    Variables.push_back("GOARM=7");
    std::vector<llvm::StringRef> Environment(Variables.begin(),
                                             Variables.end());
    const std::string Original = Dir.file(std::string("original-") + Arch);
    ASSERT_EQ(run(Go,
                  {"build", "-C", Dir.Path.str().str(), "-trimpath", "-o",
                   Original, "."},
                  Dir, Output, Environment),
              0)
        << Output;
    unsigned Stated = 0;
    for (const char *Function :
         {"main.recoverInPlace", "main.catchDeep", "main.panicDuringDefer"})
      for (const View Into : {View::HighC, View::LLVMC}) {
        SCOPED_TRACE(Function);
        SCOPED_TRACE(Into == View::HighC ? "HighC" : "LLVM C");
        const std::string C = Dir.file("unit.c");
        (void)llvm::sys::fs::remove(C);
        std::vector<std::string> Arguments = {"decompile", "--func", Function};
        if (Into == View::LLVMC)
          Arguments.push_back("--llvm");
        Arguments.insert(Arguments.end(), {"--language=c", "-o", C, Original});
        // Code the lifter cannot take fails a request for whole C, as the
        // 32-bit ARM deferreturn path Go reaches only by a recovery does in
        // the LLVM C view: no C of it calls the runtime's entries either.
        if (run(NEVERD_BINARY, Arguments, Dir, Output) != 0) {
          EXPECT_NE(Output.find("decompile failed"), std::string::npos)
              << Output;
          continue;
        }
        auto Text = llvm::MemoryBuffer::getFile(C);
        ASSERT_TRUE(static_cast<bool>(Text));
        const std::string Source = (*Text)->getBuffer().str();
        EXPECT_EQ(Source.find("neverd_go_"), std::string::npos) << Source;
        // A single function's inspection view keeps the instructions of one
        // the lifter cannot take whole as partial pseudocode, which is no C
        // and states no flow (sdk/capi/PartialSource.cpp).
        if (llvm::StringRef(Source).starts_with("/* Partial pseudocode"))
          continue;
        EXPECT_NE(Source.find(Expected), std::string::npos) << Source;
        ++Stated;
      }
    // Each target states the reason for some function.
    EXPECT_GT(Stated, 0u);
  }
}

#if defined(__linux__) && defined(__x86_64__)
/// A cgo call's C function writes the call's result through the address of
/// the `_Cfunc_` wrapper's argument words, in its caller's frame, where the
/// views' call returns none: a function that recovers and reads such a
/// result keeps its readable form in both views, marked analysis-only with
/// the reason, where its C would read a word nothing wrote. One whose cgo
/// call returns nothing states its flow as C.
TEST(GoSourceEH, ACgoResultKeepsItsReaderReadable) {
  constexpr const char *Source = R"go(package main

// static int twice(int x) { return 2 * x; }
// static void ping(void) {}
import "C"

import "fmt"

//go:noinline
func viaCgo(n int) (r int) {
	defer func() {
		if recover() != nil {
			r = -1
		}
	}()
	return int(C.twice(C.int(n)))
}

//go:noinline
func pingCgo(n int) (r int) {
	defer func() {
		if recover() != nil {
			r = -1
		}
	}()
	C.ping()
	return n + 1
}

func main() {
	fmt.Println(viaCgo(21), pingCgo(1))
}
)go";
  std::string Go, Why;
  if (!runsHere(Go, Why))
    GTEST_SKIP() << Why;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  ASSERT_TRUE(writeFile(Dir.file("main.go"), Source));
  std::string Output, Release;
  ASSERT_EQ(run(Go, {"version"}, Dir, Release), 0) << Release;
  std::smatch Version;
  ASSERT_TRUE(std::regex_search(Release, Version, std::regex(R"(go1\.(\d+))")))
      << Release;
  const int Minor = std::stoi(Version[1].str());
  if (Minor < 20)
    GTEST_SKIP() << Release << " has no go build -C";
  ASSERT_TRUE(writeFile(Dir.file("go.mod"),
                        "module fixture\n\ngo 1." +
                            std::to_string(std::min(Minor, 22)) + "\n"));
  // cgo builds the C part with the host clang.
  std::vector<std::string> Variables;
  for (const char *Name : {"PATH", "HOME", "TMPDIR"})
    if (const char *Value = std::getenv(Name))
      Variables.push_back(std::string(Name) + "=" + Value);
  Variables.push_back("GOCACHE=" + Dir.file("gocache"));
  Variables.push_back("GOPATH=" + Dir.file("gopath"));
  Variables.push_back("GOFLAGS=-mod=mod");
  Variables.push_back("GOTOOLCHAIN=local");
  Variables.push_back("CGO_ENABLED=1");
  Variables.push_back(std::string("CC=") + NEVERD_TEST_CLANG);
  std::vector<llvm::StringRef> Environment(Variables.begin(), Variables.end());
  const std::string Original = Dir.file("original");
  ASSERT_EQ(run(Go,
                {"build", "-C", Dir.Path.str().str(), "-trimpath", "-o",
                 Original, "."},
                Dir, Output, Environment),
            0)
      << Output;
  for (const View Into : {View::HighC, View::LLVMC})
    for (const char *Function : {"main.viaCgo", "main.pingCgo"}) {
      SCOPED_TRACE(Into == View::HighC ? "HighC" : "LLVM C");
      SCOPED_TRACE(Function);
      const std::string C = Dir.file("unit.c");
      (void)llvm::sys::fs::remove(C);
      std::vector<std::string> Arguments = {"decompile", "--func", Function};
      if (Into == View::LLVMC)
        Arguments.push_back("--llvm");
      Arguments.insert(Arguments.end(), {"--language=c", "-o", C, Original});
      ASSERT_EQ(run(NEVERD_BINARY, Arguments, Dir, Output), 0) << Output;
      auto Text = llvm::MemoryBuffer::getFile(C);
      ASSERT_TRUE(static_cast<bool>(Text));
      const std::string Unit = (*Text)->getBuffer().str();
      if (llvm::StringRef(Function) == "main.viaCgo") {
        EXPECT_NE(Unit.find("neverd.analysis-only"), std::string::npos) << Unit;
        EXPECT_NE(Unit.find("a word of the argument words of its call of "
                            "main._Cfunc_twice"),
                  std::string::npos)
            << Unit;
      } else {
        EXPECT_EQ(Unit.find("neverd.analysis-only"), std::string::npos) << Unit;
        EXPECT_NE(Unit.find("neverd_go_"), std::string::npos) << Unit;
      }
    }
}
#endif

} // namespace
