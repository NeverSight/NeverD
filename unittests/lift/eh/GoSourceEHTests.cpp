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
/// arm64 Linux and macOS and on x86-64 Windows, each with its own image
/// format; skips without go or clang, and elsewhere.
//===----------------------------------------------------------------------===//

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
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <vector>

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
  if (auto Buffer = llvm::MemoryBuffer::getFile(Captured))
    Output += (*Buffer)->getBuffer().str();
  return Status;
}

/// The bytes of \p Image as its loadable segments lay them out from \p Base,
/// \p Size of them: what LLVM C reads as the original loaded image storage.
std::optional<std::string> imageStorage(const std::string &Image, uint64_t Base,
                                        uint64_t Size) {
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return std::nullopt;
  }
  const auto Place = [&](std::string &Bytes, uint64_t Address,
                         llvm::StringRef Data) {
    for (uint64_t I = 0; I < Data.size(); ++I)
      if (Address + I >= Base && Address + I - Base < Size)
        Bytes[Address + I - Base] = Data[I];
  };
  if (const auto *MachO =
          llvm::dyn_cast<llvm::object::MachOObjectFile>(Binary->getBinary())) {
    std::string Bytes(Size, '\0');
    const llvm::StringRef File = MachO->getData();
    for (const auto &Command : MachO->load_commands()) {
      if (Command.C.cmd != llvm::MachO::LC_SEGMENT_64)
        continue;
      const llvm::MachO::segment_command_64 Segment =
          MachO->getSegment64LoadCommand(Command);
      if (Segment.fileoff < File.size())
        Place(Bytes, Segment.vmaddr,
              File.substr(Segment.fileoff, Segment.filesize));
    }
    return Bytes;
  }
  // A PE image's sections lie at their addresses from the image base, each
  // as long as its virtual size where the file holds more.
  if (const auto *COFF =
          llvm::dyn_cast<llvm::object::COFFObjectFile>(Binary->getBinary())) {
    std::string Bytes(Size, '\0');
    for (const llvm::object::SectionRef &Section : COFF->sections()) {
      const llvm::object::coff_section *Header = COFF->getCOFFSection(Section);
      llvm::ArrayRef<uint8_t> Contents;
      if (llvm::Error Error = COFF->getSectionContents(Header, Contents)) {
        llvm::consumeError(std::move(Error));
        continue;
      }
      uint64_t Length = Contents.size();
      if (Header->VirtualSize && Header->VirtualSize < Length)
        Length = Header->VirtualSize;
      Place(Bytes, COFF->getImageBase() + Header->VirtualAddress,
            llvm::StringRef(reinterpret_cast<const char *>(Contents.data()),
                            Length));
    }
    return Bytes;
  }
  const auto *ELF =
      llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(Binary->getBinary());
  if (!ELF)
    return std::nullopt;
  auto Headers = ELF->getELFFile().program_headers();
  if (!Headers) {
    llvm::consumeError(Headers.takeError());
    return std::nullopt;
  }
  std::string Bytes(Size, '\0');
  const llvm::StringRef File = ELF->getData();
  for (const auto &Header : *Headers) {
    if (Header.p_type != llvm::ELF::PT_LOAD || Header.p_vaddr < Base)
      continue;
    for (uint64_t I = 0; I < Header.p_filesz; ++I)
      if (Header.p_vaddr - Base + I < Size && Header.p_offset + I < File.size())
        Bytes[Header.p_vaddr - Base + I] = File[Header.p_offset + I];
  }
  return Bytes;
}

/// The absolute addresses \p Image keeps in its storage from \p Base,
/// \p Size bytes (\p Bytes): each slot's offset there and the offset of the
/// address it holds, as the loader's records of a position-independent image
/// name them, PE base relocations and Mach-O rebases. None for an image that
/// keeps no such record, as an ELF executable linked at its address, which
/// its storage takes instead.
std::optional<std::vector<std::pair<uint64_t, uint64_t>>>
imagePointers(const std::string &Image, uint64_t Base, uint64_t Size,
              const std::string &Bytes) {
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return std::nullopt;
  }
  std::vector<std::pair<uint64_t, uint64_t>> Pointers;
  // The address a slot of the storage holds, where it holds one of the image.
  const auto Note = [&](uint64_t Slot) {
    if (Slot < Base || Slot - Base + 8 > Size)
      return;
    uint64_t Value = 0;
    for (unsigned I = 0; I < 8; ++I)
      Value |= uint64_t(uint8_t(Bytes[Slot - Base + I])) << (8 * I);
    if (Value >= Base && Value - Base <= Size)
      Pointers.emplace_back(Slot - Base, Value - Base);
  };
  if (auto *MachO =
          llvm::dyn_cast<llvm::object::MachOObjectFile>(Binary->getBinary())) {
    llvm::Error Error = llvm::Error::success();
    for (const llvm::object::MachORebaseEntry &Entry :
         MachO->rebaseTable(Error))
      Note(Entry.address());
    if (Error) {
      llvm::consumeError(std::move(Error));
      return std::nullopt;
    }
    return Pointers;
  }
  if (const auto *COFF =
          llvm::dyn_cast<llvm::object::COFFObjectFile>(Binary->getBinary())) {
    for (const llvm::object::BaseRelocRef &Reloc : COFF->base_relocs()) {
      uint8_t Type = 0;
      uint32_t RVA = 0;
      if (llvm::Error Error = Reloc.getType(Type)) {
        llvm::consumeError(std::move(Error));
        return std::nullopt;
      }
      if (llvm::Error Error = Reloc.getRVA(RVA)) {
        llvm::consumeError(std::move(Error));
        return std::nullopt;
      }
      if (Type == llvm::COFF::IMAGE_REL_BASED_DIR64)
        Note(COFF->getImageBase() + RVA);
    }
    return Pointers;
  }
  return std::nullopt;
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
};

/// Recovers a panic in place, rewrites named results in deferred calls,
/// registers deferred calls in a loop and past the open-coded limit,
/// recovers two frames down, panics while a panic unwinds, recovers only in
/// the deferred call itself, and through a compiler wrapper; ends a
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
  setvbuf(stdout, NULL, _IOLBF, 0);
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
#if !(((defined(__linux__) || defined(__APPLE__)) &&                           \
       (defined(__x86_64__) || defined(__aarch64__))) ||                       \
      (defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))))
  Why = "the Go lowering runs translated Go on x86-64 and arm64 Linux and "
        "macOS, and on x86-64 Windows";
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
  ASSERT_TRUE(writeFile(Dir.file("go.mod"), "module fixture\n\ngo 1.22\n"));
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
  if (!GoFlags.empty())
    Build.insert(Build.end(), {"-gcflags", GoFlags.str()});
  Build.insert(Build.end(), {"-o", Original, "."});
  // The release the lane qualifies, with each result.
  std::string Release;
  ASSERT_EQ(run(Go, {"version"}, Dir, Release, Environment), 0) << Release;
  Release = llvm::StringRef(Release).trim().str();
  SCOPED_TRACE(Release);
  testing::Test::RecordProperty("GoToolchain", Release);
  ASSERT_EQ(run(Go, Build, Dir, Output, Environment), 0) << Output;
  ASSERT_EQ(run(Original, {}, Dir, Want), 0) << Want;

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
      const auto Bytes = imageStorage(Original, Extent.first, Extent.second);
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
          imagePointers(Original, Extent.first, Extent.second, *Bytes);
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
        std::string Table;
        for (const auto &[Slot, Target] : *Pointers)
          Table += "    {" + std::to_string(Slot) + "u, " +
                   std::to_string(Target) + "u},\n";
        const std::string Relocation = Dir.file(Name + "_relocate.c");
        ASSERT_TRUE(writeFile(
            Relocation,
            "#include <stddef.h>\n#include <stdint.h>\nextern uint8_t " + Name +
                "[];\nstatic const uint64_t neverd_pointers[][2] = {\n" +
                Table +
                "    {0u, 0u}};\n__attribute__((constructor)) static void "
                "neverd_relocate(void) {\n  for (size_t i = 0; i + 1 < "
                "sizeof neverd_pointers / sizeof neverd_pointers[0]; ++i)\n"
                "    *(uint64_t *)(" +
                Name + " + neverd_pointers[i][0]) = (uint64_t)(uintptr_t)(" +
                Name + " + neverd_pointers[i][1]);\n}\n"));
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
  EXPECT_EQ(run(Program, {}, Dir, Got), 0) << Got;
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

TEST(GoSourceEH, DeferredCallsPanicsAndRecoversRunAsTheOriginalDoes) {
  const GoFixture F{DeferFixture,
                    {"main.recoverInPlace", "main.namedResultRewrite",
                     "main.heapDefersInLoop", "main.overThreshold",
                     "main.catchDeep", "main.panicDuringDefer",
                     "main.indirectRecover", "main.viaWrapper",
                     "main.goexitWithDefer", "main.catchLoop", "main.crash"},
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

} // namespace
