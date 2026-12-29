//===- DebugFrameNameTests.cpp - Names of variables in a frame -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A call prints the variable the source passes, wherever the compiler put it
/// and whatever its debug information counts the place from.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"
#include "gtest/gtest.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

/// Each callee is handed the variable its name ends in.
constexpr char kSource[] = R"(
typedef unsigned long long u64;
typedef unsigned char u8;
#ifdef _WIN32
#define SHOWN __declspec(dllexport) __declspec(noinline)
#else
#define SHOWN __attribute__((noinline))
#endif
volatile unsigned One = 1;
#define TAKES(T, X) SHOWN void take_##X(T *p) { *p += (T)One; }
#define FILLS(N, X) \
  SHOWN void take_##X(u8 *p) { for (int i = 0; i < N; ++i) p[i] = (u8)(i + One); }
TAKES(unsigned, count) TAKES(u64, total) TAKES(unsigned short, half)
TAKES(u8, flag) TAKES(unsigned, inner) TAKES(u64, late) TAKES(unsigned, sum)
TAKES(unsigned, first) TAKES(unsigned short, last)
FILLS(12, text) FILLS(20, list) FILLS(9, middle)
SHOWN unsigned many(unsigned a, unsigned b, unsigned c, unsigned d, unsigned e,
                    unsigned f, unsigned g, unsigned h, unsigned i, unsigned j) {
  return a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + h * 8 + i * 9 + j;
}

/* Variables of the function, and a call that passes words on the stack. */
SHOWN unsigned several(unsigned a, unsigned b) {
  unsigned count = a;
  u8 text[12];
  u64 total = b;
  unsigned short half = (unsigned short)(a ^ b);
  u8 flag = (u8)b;
  take_text(text);
  take_count(&count);
  take_total(&total);
  take_half(&half);
  take_flag(&flag);
  return many(count, text[1], (unsigned)total, half, flag, a, b, text[2],
              text[3], 7) + text[4];
}
/* None that asks for more than the alignment every stack has. */
SHOWN unsigned narrow(unsigned a, unsigned b) {
  unsigned first = a;
  u8 middle[9];
  unsigned short last = (unsigned short)b;
  take_middle(middle);
  take_last(&last);
  take_first(&first);
  return many(first, middle[1], last, a, b, 5, 6, 7, 8, 9) + middle[8];
}
/* Variables of its scopes, which may share their storage. */
SHOWN unsigned scoped(unsigned a, unsigned b) {
  unsigned sum = a;
  take_sum(&sum);
  {
    unsigned inner = b;
    u8 list[20];
    take_list(list);
    take_inner(&inner);
    sum += inner + list[3];
  }
  if (sum & 1) {
    u64 late = sum;
    take_late(&late);
    sum += (unsigned)late;
  }
  return sum;
}
)";

const std::vector<std::string> kSeveral = {"count", "text", "total", "half",
                                           "flag"};
const std::vector<std::string> kNarrow = {"first", "middle", "last"};
const std::vector<std::string> kScoped = {"sum", "list", "inner", "late"};

class DebugFrameNames : public NeverDLiftTest {
protected:
  static std::string textOf(const fs::path &File) {
    std::ifstream Input(File);
    return {std::istreambuf_iterator<char>(Input), {}};
  }
  static bool names(llvm::StringRef Text, llvm::StringRef Name) {
    const auto IsPart = [](char C) { return llvm::isAlnum(C) || C == '_'; };
    for (size_t At = Text.find(Name); At != llvm::StringRef::npos;
         At = Text.find(Name, At + 1))
      if ((At == 0 || !IsPart(Text[At - 1])) &&
          (At + Name.size() == Text.size() || !IsPart(Text[At + Name.size()])))
        return true;
    return false;
  }
  /// What \p Function of \p C passes to the callee that takes \p Variable.
  static std::string argument(const std::string &C, const std::string &Function,
                              const std::string &Variable) {
    size_t Begin = 0;
    do {
      Begin = C.find(" " + Function + "(", Begin + 1);
      if (Begin == std::string::npos)
        return {};
    } while (C.find_first_of("{;", Begin) != C.find('{', Begin));
    const std::string Call = "take_" + Variable + "(";
    const size_t At = C.find(Call, Begin);
    if (At == std::string::npos || At > C.find("\n}", Begin))
      return {};
    return C.substr(At + Call.size(), C.find(';', At) - At - Call.size());
  }

  /// Exports \p Image in both views, where \p Function hands each of
  /// \p Variables to its callee by its own name, or by none unless \p Named.
  void expectNames(const fs::path &Image, const std::string &Function,
                   const std::vector<std::string> &Variables, bool Named) {
    for (const bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM ? "LLVM C" : "HighC");
      const fs::path C = Image.string() + (LLVM ? ".llvm.c" : ".high.c");
      std::vector<std::string> Arguments{"decompile", "-o", C.string(),
                                         Image.string()};
      if (LLVM)
        Arguments.insert(Arguments.begin() + 1, "--llvm");
      if (!fs::exists(C)) {
        const auto Decompiled = exec(ndBin(), Arguments);
        ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
      }
      const std::string Text = textOf(C);
      for (const std::string &Variable : Variables) {
        const std::string Passed = argument(Text, Function, Variable);
        ASSERT_FALSE(Passed.empty()) << Function << ' ' << Variable << Text;
        if (Named)
          EXPECT_TRUE(names(Passed, Variable)) << Variable << " is " << Passed;
        for (const auto *Others : {&kSeveral, &kNarrow, &kScoped})
          for (const std::string &Other : *Others)
            EXPECT_TRUE(Other == Variable || !names(Passed, Other))
                << Variable << " is " << Passed;
      }
    }
  }
};

TEST_F(DebugFrameNames, ElfFramesNameWhatACallIsHanded) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the fixture requires cross-target clang";
  if (!exec("ld.lld", {"--version"}).ok())
    GTEST_SKIP() << "ld.lld is unavailable";
  const fs::path Source = tmpFile("names.c");
  std::ofstream(Source) << kSource;
  const auto Build = [&](const std::string &Target,
                         std::vector<std::string> Options) {
    fs::path Image = tmpFile(Target);
    for (const std::string &Option : Options)
      Image += Option;
    Image += ".so";
    std::vector<std::string> Arguments{"--target=" + Target,
                                       "-g",
                                       "-ffreestanding",
                                       "-fPIC",
                                       "-shared",
                                       "-fvisibility=hidden",
                                       "-nostdlib",
                                       "-fuse-ld=lld",
                                       Source.string(),
                                       "-o",
                                       Image.string()};
    Arguments.insert(Arguments.begin() + 1, Options.begin(), Options.end());
    const auto Built = exec(NEVERD_TEST_CLANG, Arguments);
    EXPECT_TRUE(Built.ok()) << Built.err;
    return Image;
  };
  struct {
    const char *Target;
    std::vector<std::string> Options;
    bool Named = true;
  } const Cases[] = {
      {"x86_64-linux-gnu", {"-O0"}},
      {"x86_64-linux-gnu", {"-O2"}},
      {"x86_64-linux-gnu", {"-O2", "-fno-omit-frame-pointer"}},
      {"i686-linux-gnu", {"-O0"}},
      // Calls push their arguments here.
      {"i686-linux-gnu", {"-O2"}},
      {"i686-linux-gnu", {"-Os"}},
      // It keeps the addresses in variables of its own.
      {"aarch64-linux-gnu", {"-O0"}, /*Named=*/false},
      {"aarch64-linux-gnu", {"-O2"}},
      // The unwind tables of 32-bit ARM say nothing of its frames.
      {"armv7-linux-gnueabihf", {"-O2"}},
      {"riscv64-linux-gnu", {"-O2"}},
  };
  for (const auto &Case : Cases) {
    std::string Name = Case.Target;
    for (const std::string &Option : Case.Options)
      Name += " " + Option;
    SCOPED_TRACE(Name);
    const fs::path Image = Build(Case.Target, Case.Options);
    expectNames(Image, "several", kSeveral, Case.Named);
    expectNames(Image, "narrow", kNarrow, Case.Named);
    expectNames(Image, "scoped", kScoped, /*Named=*/false);
  }
}

TEST_F(DebugFrameNames, PDBsNameWhatACallIsHanded) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "the PE fixture requires cross-target clang";
  if (!exec("lld-link", {"--version"}).ok())
    GTEST_SKIP() << "lld-link is unavailable";
  const fs::path Source = tmpFile("names.c");
  std::ofstream(Source) << kSource;
  struct {
    const char *Target;
    const char *Machine;
  } const Machines[] = {
      {"x86_64-pc-windows-msvc", "/machine:x64"},
      {"i686-pc-windows-msvc", "/machine:x86"},
      {"aarch64-pc-windows-msvc", "/machine:arm64"},
  };
  for (const auto &Machine : Machines)
    for (const char *Level : {"-O0", "-O2"}) {
      SCOPED_TRACE(std::string(Machine.Target) + " " + Level);
      const fs::path Base = tmpFile(std::string(Machine.Target) + Level);
      const std::string Object = Base.string() + ".obj",
                        Image = Base.string() + ".dll";
      const auto Compiled =
          exec(NEVERD_TEST_CLANG, {std::string("--target=") + Machine.Target,
                                   "-ffreestanding", Level, "-g", "-gcodeview",
                                   "-c", Source.string(), "-o", Object});
      ASSERT_TRUE(Compiled.ok()) << Compiled.err;
      const auto Linked =
          exec("lld-link",
               {"/dll", "/noentry", "/nodefaultlib", Machine.Machine, "/debug",
                "/safeseh:no", "/pdb:" + Base.string() + ".pdb",
                "/out:" + Image, Object});
      ASSERT_TRUE(Linked.ok()) << Linked.err;
      // Unoptimized code for ARM64 keeps the addresses in variables of its
      // own. 32-bit x86 aligns the frame of a 64-bit variable by an amount
      // these records do not state.
      const llvm::StringRef Target = Machine.Target;
      const bool Kept =
          Target.starts_with("aarch64") && llvm::StringRef(Level) == "-O0";
      const bool Aligned = Target.starts_with("i686");
      expectNames(Image, "several", kSeveral, /*Named=*/!Kept && !Aligned);
      expectNames(Image, "narrow", kNarrow, /*Named=*/!Kept);
      expectNames(Image, "scoped", kScoped, /*Named=*/false);
    }
}

} // namespace
