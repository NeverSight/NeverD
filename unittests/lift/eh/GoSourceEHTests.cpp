//===- GoSourceEHTests.cpp - Go defer, panic and recover as C -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Builds a Go program with the host's Go toolchain, translates the functions
/// of it that defer, panic and recover to LLVM C, and runs that C from a C
/// main that prints what the program's main prints, linked with the support
/// library's Go routines and the original image's storage: the two must
/// print the same. Every function the translated C calls is translated too,
/// as the link names them; a call of the Go runtime the support library does
/// not stand for fails the test. Skips without go or clang, and on a host
/// other than x86-64 Linux.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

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
/// the deferred call itself, and through a compiler wrapper.
constexpr const char *DeferFixture = R"go(package main

import "fmt"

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

func main() {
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
}
)go";

constexpr const char *DeferDriver = R"c(#include <stdint.h>
#include <stdio.h>

uint64_t main_recoverInPlace(uint32_t) __asm__("main.recoverInPlace");
uint64_t main_namedResultRewrite(uint64_t) __asm__("main.namedResultRewrite");
uint64_t main_heapDefersInLoop(uint64_t) __asm__("main.heapDefersInLoop");
uint64_t main_overThreshold(uint64_t) __asm__("main.overThreshold");
uint64_t main_catchDeep(uint32_t) __asm__("main.catchDeep");
uint32_t main_panicDuringDefer(void) __asm__("main.panicDuringDefer");
uint64_t main_indirectRecover(void) __asm__("main.indirectRecover");
uint64_t main_viaWrapper(uint64_t) __asm__("main.viaWrapper");

static long long word(uint64_t value) { return (long long)(int64_t)value; }
static const char *boolean(uint32_t value) {
  return (value & 0xff) ? "true" : "false";
}

int main(void) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  printf("recoverInPlace(true) = %lld\n", word(main_recoverInPlace(1)));
  printf("recoverInPlace(false) = %lld\n", word(main_recoverInPlace(0)));
  printf("namedResultRewrite(5) = %lld\n", word(main_namedResultRewrite(5)));
  printf("heapDefersInLoop(4) = %lld\n", word(main_heapDefersInLoop(4)));
  printf("overThreshold(3) = %lld\n", word(main_overThreshold(3)));
  printf("catchDeep(true) = %lld\n", word(main_catchDeep(1)));
  printf("catchDeep(false) = %lld\n", word(main_catchDeep(0)));
  printf("panicDuringDefer() = %s\n", boolean(main_panicDuringDefer()));
  printf("indirectRecover() = %lld\n", word(main_indirectRecover()));
  printf("viaWrapper(9) = %lld\n", word(main_viaWrapper(9)));
  return 0;
}
)c";

/// Whether this host builds, translates and runs the programs, with the Go
/// toolchain \p Go found: x86-64 Linux, go and clang.
bool runsHere(std::string &Go, std::string &Why) {
#if !defined(__linux__) || !defined(__x86_64__)
  Why = "the Go lowering runs translated Go on x86-64 Linux";
  return false;
#else
  const std::string Clang = NEVERD_TEST_CLANG;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang)) {
    Why = "no host clang";
    return false;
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

/// The program \p F translated to \p Into: builds the original, translates
/// its asked functions and those the link reports undefined, and runs the C
/// main against them at \p Level. What each printed goes to \p Want and
/// \p Got.
void translateAndRun(const GoFixture &F, View Into, const char *Level,
                     std::string &Want, std::string &Got) {
  std::string Go, Why;
  if (!runsHere(Go, Why))
    GTEST_SKIP() << Why;
  const std::string Clang = NEVERD_TEST_CLANG;
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  ASSERT_TRUE(writeFile(Dir.file("main.go"), F.Source));
  ASSERT_TRUE(writeFile(Dir.file("go.mod"), "module fixture\n\ngo 1.22\n"));
  const std::string Original = Dir.file("original");
  std::string Output;
  // The toolchain builds from the scratch directory with its own caches.
  const std::string Cache = Dir.file("gocache"), Path = Dir.file("gopath");
  std::vector<std::string> Variables;
  for (const char *Name : {"PATH", "HOME", "TMPDIR"})
    if (const char *Value = std::getenv(Name))
      Variables.push_back(std::string(Name) + "=" + Value);
  Variables.push_back("GOCACHE=" + Cache);
  Variables.push_back("GOPATH=" + Path);
  Variables.push_back("GOFLAGS=-mod=mod");
  Variables.push_back("GOTOOLCHAIN=local");
  Variables.push_back("CGO_ENABLED=0");
  std::vector<llvm::StringRef> Environment(Variables.begin(), Variables.end());
  ASSERT_EQ(run(Go,
                {"build", "-C", Dir.Path.str().str(), "-trimpath", "-o",
                 Original, "."},
                Dir, Output, Environment),
            0)
      << Output;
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
    static const std::regex Storage(
        R"re(/\* neverd\.image: 0x([0-9A-Fa-f]+) \(original loaded image storage\) \*/\s*extern uint8_t (\w+)\[(\d+)\];)re");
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
  const std::string Program = Dir.file("translated");
  static const std::regex Undefined("undefined reference to `([^']+)'");
  int Linked = -1;
  for (unsigned Round = 0; Round < 8 && Linked != 0; ++Round) {
    std::vector<std::string> Storage;
    for (const auto &[Name, Extent] : Images) {
      const auto Bytes = imageStorage(Original, Extent.first, Extent.second);
      ASSERT_TRUE(Bytes.has_value()) << Name;
      const std::string Raw = Dir.file(Name + ".bin");
      ASSERT_TRUE(writeFile(Raw, *Bytes));
      const std::string Assembly = Dir.file(Name + "_image.S");
      ASSERT_TRUE(writeFile(Assembly, ".section .rodata\n.globl " + Name +
                                          "\n.p2align 4\n" + Name +
                                          ":\n.incbin \"" + Raw + "\"\n"));
      const std::string Object = Dir.file(Name + "_image.o");
      ASSERT_EQ(run(Clang, {"-c", Assembly, "-o", Object}, Dir, Output), 0)
          << Output;
      Storage.push_back(Object);
    }
    std::vector<std::string> Link = {Level, Driver};
    Link.insert(Link.end(), Objects.begin(), Objects.end());
    Link.insert(Link.end(), Storage.begin(), Storage.end());
    Link.insert(Link.end(), {"-I", Support, Support + "/neverd_go.c",
                             "-pthread", "-o", Program});
    Linked = run(Clang, Link, Dir, Output);
    if (Linked == 0)
      break;
    std::set<std::string> Missing;
    for (std::sregex_iterator It(Output.begin(), Output.end(), Undefined), End;
         It != End; ++It)
      Missing.insert((*It)[1]);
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
}

TEST(GoSourceEH, DeferredCallsPanicsAndRecoversRunAsTheOriginalDoes) {
  const GoFixture F{DeferFixture,
                    {"main.recoverInPlace", "main.namedResultRewrite",
                     "main.heapDefersInLoop", "main.overThreshold",
                     "main.catchDeep", "main.panicDuringDefer",
                     "main.indirectRecover", "main.viaWrapper"},
                    DeferDriver};
  for (const View Into : {View::HighC, View::LLVMC})
    for (const char *Level : {"-O0", "-O2"}) {
      SCOPED_TRACE(Into == View::HighC ? "HighC" : "LLVM C");
      SCOPED_TRACE(Level);
      std::string Want, Got;
      translateAndRun(F, Into, Level, Want, Got);
      if (testing::Test::IsSkipped() || testing::Test::HasFatalFailure())
        return;
      EXPECT_EQ(Got, Want);
    }
}

} // namespace
