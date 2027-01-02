//===- WindowsEHModesCorpusTests.cpp - Windows EH mode gates ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../core/SourceCallExecution.h"
#include "../../eh/OriginalImageStorage.h"
#include "WindowsEHCorpusManifest.h"
#include "gtest/gtest.h"

#include "neverd/backend/codegen/COFF/COFFExceptionPatch.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/backend/llvm/WindowsEHNativeSource.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/RegistrationState.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/SEHArm32Cookie.h"
#include "neverd/ir/low/SEHArm64Cookie.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFException.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <filesystem>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace llvm;
using namespace neverd;
using namespace neverd::test;

namespace {

struct ArtifactSelector {
  StringRef Name;
  StringRef Toolchain;
  StringRef Architecture;
  StringRef CxxFormat;
  bool SecurityCookie = false;
  StringRef Optimization;
  int VisualStudioYear = 2022;
};

Expected<std::vector<WindowsEHArtifactExpectation>> loadExpectations() {
  const std::filesystem::path ManifestPath =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / "manifests" /
      "windows-eh.json";
  return loadWindowsEHCorpusManifest(ManifestPath.string(), true);
}

bool matches(const WindowsEHArtifactExpectation &Expectation,
             const ArtifactSelector &Selector) {
  return Expectation.Name == Selector.Name &&
         Expectation.Toolchain == Selector.Toolchain &&
         Expectation.Architecture == Selector.Architecture &&
         Expectation.CxxFormat == Selector.CxxFormat &&
         Expectation.SecurityCookie == Selector.SecurityCookie &&
         Expectation.Optimization == Selector.Optimization &&
         Expectation.VisualStudioYear == Selector.VisualStudioYear;
}

Expected<const WindowsEHArtifactExpectation *>
selectUnique(ArrayRef<WindowsEHArtifactExpectation> Expectations,
             const ArtifactSelector &Selector) {
  const WindowsEHArtifactExpectation *Match = nullptr;
  for (const WindowsEHArtifactExpectation &Expectation : Expectations) {
    if (!matches(Expectation, Selector))
      continue;
    if (Match)
      return createStringError(inconvertibleErrorCode(),
                               "duplicate Windows EH corpus selector");
    Match = &Expectation;
  }
  if (!Match)
    return createStringError(inconvertibleErrorCode(),
                             "missing Windows EH corpus selector");
  return Match;
}

/// The C the CLI prints for \p Input: HighC, or LLVM C with \p LLVMC.  HighC
/// follows the program's language unless \p Language names one.
Expected<std::string> decompileToSource(const std::filesystem::path &Input,
                                        unsigned TimeoutSeconds = 120,
                                        ArrayRef<StringRef> Options = {},
                                        bool LLVMC = false,
                                        StringRef Language = "source") {
  SmallString<128> OutputPath;
  if (std::error_code EC = sys::fs::createTemporaryFile(
          "neverd-windows-eh-mode", "c", OutputPath))
    return createStringError(EC, "cannot create HighC output");
  FileRemover RemoveOutput(OutputPath);

  SmallString<128> StdoutPath;
  if (std::error_code EC = sys::fs::createTemporaryFile(
          "neverd-windows-eh-mode", "stdout", StdoutPath))
    return createStringError(EC, "cannot create stdout capture");
  FileRemover RemoveStdout(StdoutPath);

  SmallString<128> StderrPath;
  if (std::error_code EC = sys::fs::createTemporaryFile(
          "neverd-windows-eh-mode", "stderr", StderrPath))
    return createStringError(EC, "cannot create stderr capture");
  FileRemover RemoveStderr(StderrPath);

  const std::string InputString = Input.string();
  const std::string OutputString = OutputPath.str().str();
  SmallVector<StringRef, 10> Args{NEVERD_BINARY, "decompile", "--no-debug"};
  const std::string LanguageOption = ("--language=" + Language).str();
  if (LLVMC)
    Args.push_back("--llvm");
  else
    Args.append({"--no-opt", LanguageOption});
  Args.append({"-o", OutputString});
  Args.append(Options.begin(), Options.end());
  Args.push_back(InputString);
  std::optional<StringRef> Redirects[] = {std::nullopt, StdoutPath.str(),
                                          StderrPath.str()};
  std::string ProgramError;
  const int Exit =
      sys::ExecuteAndWait(NEVERD_BINARY, Args, std::nullopt, Redirects,
                          TimeoutSeconds, 0, &ProgramError);
  if (Exit != 0) {
    std::string Diagnostic = ProgramError;
    if (auto StderrOrErr = MemoryBuffer::getFile(StderrPath.str()))
      Diagnostic += (*StderrOrErr)->getBuffer().str();
    return createStringError(inconvertibleErrorCode(),
                             "source decompile failed with exit %d: %s", Exit,
                             Diagnostic.c_str());
  }

  auto OutputOrErr = MemoryBuffer::getFile(OutputPath.str());
  if (!OutputOrErr)
    return createStringError(OutputOrErr.getError(),
                             "cannot read HighC output");
  if ((*OutputOrErr)->getBuffer().empty())
    return createStringError(inconvertibleErrorCode(), "HighC output is empty");
  return (*OutputOrErr)->getBuffer().str();
}

struct AnalysisModeCase {
  ArtifactSelector Selector;
  std::vector<std::vector<StringRef>> RequiredGuardedTokenGroups;
};

std::vector<StringRef> guardedAnalysisBlocks(StringRef Output) {
  constexpr StringLiteral Marker("/* neverd.analysis-only:");
  std::vector<StringRef> Blocks;
  size_t Cursor = 0;
  while (Cursor < Output.size()) {
    const size_t Begin = Output.find(Marker, Cursor);
    if (Begin == StringRef::npos)
      break;
    const size_t Next = Output.find(Marker, Begin + Marker.size());
    const size_t End = Next == StringRef::npos ? Output.size() : Next;
    Blocks.push_back(Output.slice(Begin, End));
    Cursor = End;
  }
  return Blocks;
}

bool containsEveryToken(StringRef Block, ArrayRef<StringRef> Tokens) {
  return llvm::all_of(Tokens,
                      [&](StringRef Token) { return Block.contains(Token); });
}

TEST(WindowsEHModesCorpus,
     DecompileMatrixFailsClosedWithAuditableExceptionMetadata) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());

  const std::array<AnalysisModeCase, 11> Cases{{
      {{"cxx_eh_probe", "msvc", "x86_64", "fh3", false, "o0"},
       {{"cxx.format=fh3", "encoding=x64-"}}},
      {{"cxx_eh_probe", "clang-cl", "x86_64", "fh3", true, "o2"},
       {{"cxx.format=fh3", "encoding=x64-"}}},
      {{"seh_probe", "clang-cl", "x86_64", "fh3", false, "o0"},
       {{"seh.scope[", "encoding=x64-"}}},
      {{"cxx_eh_probe", "msvc", "x86_64", "fh4", false, "o2"},
       {{"cxx.format=fh4", "encoding=x64-"}}},
      {{"xcpt4", "msvc", "x86_64", "fh4", true, "o0"},
       {{"seh.scope[", "gs.cookie_offset="}}},
      {{"cxx_eh_probe", "clang-cl", "x86", "native", false, "o0"},
       {{"encoding=x86-cxx-funcinfo", "ip_states=0"}}},
      {{"seh_probe", "msvc", "x86", "native", true, "o2"},
       {{"encoding=x86-scope-table-eh4", "personality=_except_handler4"}}},
      {{"cxx_eh_probe", "msvc", "arm", "native", true, "o0"},
       {{"cxx.format=fh3", "encoding=arm32-", "gs.cookie_offset="}}},
      {{"seh_probe", "msvc", "arm", "native", false, "o2"},
       {{"seh.scope[", "encoding=arm32-"}}},
      {{"cxx_eh_probe", "msvc", "aarch64", "native", true, "o0"},
       {{"cxx.format=fh3", "encoding=arm64-", "gs.cookie_offset="}}},
      {{"seh_probe", "clang-cl", "aarch64", "native", false, "o2"},
       {{"seh.scope[", "encoding=arm64-"}}},
  }};

  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);
  for (const AnalysisModeCase &TestCase : Cases) {
    SCOPED_TRACE((TestCase.Selector.Toolchain + "/" +
                  TestCase.Selector.Architecture + "/" +
                  TestCase.Selector.CxxFormat + "/" +
                  (TestCase.Selector.SecurityCookie ? "gs" : "no-gs") + "/" +
                  TestCase.Selector.Optimization + "/" + TestCase.Selector.Name)
                     .str());
    auto ExpectationOrErr = selectUnique(*ExpectationsOrErr, TestCase.Selector);
    ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
        << toString(ExpectationOrErr.takeError());
    // Structured EH belongs to the source view. Explicit C retains native
    // callbacks and cannot invent a separate C ABI for an embedded handler.
    auto OutputOrErr =
        decompileToSource(CorpusRoot / (*ExpectationOrErr)->Path);
    if (!OutputOrErr) {
      ADD_FAILURE() << toString(OutputOrErr.takeError());
      continue;
    }
    StringRef Output(*OutputOrErr);
    const std::vector<StringRef> GuardedBlocks = guardedAnalysisBlocks(Output);
    ASSERT_FALSE(GuardedBlocks.empty());
    for (const std::vector<StringRef> &RequiredTokens :
         TestCase.RequiredGuardedTokenGroups) {
      // A region without a provable lexical range keeps its native dispatch
      // as an annotated block instead of a try the runtime would not run.
      const bool Found = llvm::any_of(GuardedBlocks, [&](StringRef Block) {
        return Block.contains("neverd.exception") &&
               Block.contains("highir.structured_regions=") &&
               Block.contains("fallback_regions=") &&
               (Block.contains("__try") || Block.contains("try {") ||
                Block.contains("unstructured SEH region [") ||
                Block.contains("C++ unwind-table region [")) &&
               containsEveryToken(Block, RequiredTokens);
      });
      std::string TokenList;
      for (StringRef Token : RequiredTokens) {
        if (!TokenList.empty())
          TokenList += ", ";
        TokenList += Token.str();
      }
      EXPECT_TRUE(Found) << "no guarded analysis-only function contains: "
                         << TokenList;
    }
  }
}

TEST(WindowsEHModesCorpus, DecompilesOptimizedFH3ProtectedSourceProjection) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);
  for (bool SecurityCookie : {false, true}) {
    SCOPED_TRACE(SecurityCookie ? "gs" : "no-gs");
    auto ExpectationOrErr =
        selectUnique(*ExpectationsOrErr, {"cxx_eh_probe", "msvc", "x86_64",
                                          "fh3", SecurityCookie, "o2"});
    ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
        << toString(ExpectationOrErr.takeError());
    auto OutputOrErr =
        decompileToSource(CorpusRoot / (*ExpectationOrErr)->Path);
    ASSERT_TRUE(static_cast<bool>(OutputOrErr))
        << toString(OutputOrErr.takeError());
    EXPECT_TRUE(StringRef(*OutputOrErr).contains("cxx.format=fh3"));
    EXPECT_FALSE(guardedAnalysisBlocks(*OutputOrErr).empty());
  }
}

TEST(WindowsEHModesCorpus, DecompilesRegistrationCalleeProofCycles) {
  const std::filesystem::path CorpusRoot =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / "corpus/windows-eh";
  const std::array<StringRef, 5> Inputs{{
      "msvc/vs2019/x86/native/gs/o2/windows-seh-tests/"
      "xcpt4-msvc-x86-native-gs-o2.exe",
      "msvc/x86/native/gs/o0/windows-seh-tests/"
      "xframe_eh_exe-msvc-x86-native-gs-o0.exe",
      "msvc/x86/native/gs/o0/windows-seh-tests/"
      "xframe_eh_dll-msvc-x86-native-gs-o0.dll",
      "msvc/x86/native/no-gs/o0/windows-seh-tests/"
      "xframe_eh_dll-msvc-x86-native-no-gs-o0.dll",
      "msvc/x86/native/gs/o2/windows-seh-tests/"
      "xframe_eh_dll-msvc-x86-native-gs-o2.dll",
  }};
  for (StringRef Input : Inputs) {
    SCOPED_TRACE(Input.str());
    // These are complete test applications, including the multi-megabyte
    // optimized xcpt4 source projection. Allow slower workers more than the
    // small probes' 120 seconds, within this corpus's 300-second CTest limit.
    auto OutputOrErr =
        decompileToSource(CorpusRoot / Input.str(), /*TimeoutSeconds=*/240);
    ASSERT_TRUE(static_cast<bool>(OutputOrErr))
        << toString(OutputOrErr.takeError());
    EXPECT_TRUE(StringRef(*OutputOrErr).contains("encoding=x86-"));
    EXPECT_FALSE(guardedAnalysisBlocks(*OutputOrErr).empty());
    if (Input == Inputs.front()) {
      // The normal path calls a `__finally` past the registers its handler
      // reloads: code of the function that holds the body, not functions.
      for (const char *Address : {"402812", "40288B", "402953"}) {
        SCOPED_TRACE(Address);
        const StringRef Output(*OutputOrErr);
        EXPECT_FALSE(Output.contains(std::string("/* neverd.entry: 0x") +
                                     Address + " */"));
        EXPECT_FALSE(Output.contains(std::string("sub_") + Address + "("));
      }
      const std::string Marker = "/* neverd.entry: 0x4065C3 */";
      const size_t Start = OutputOrErr->find(Marker);
      ASSERT_NE(Start, std::string::npos);
      StringRef Body =
          StringRef(*OutputOrErr).drop_front(Start + Marker.size());
      Body = Body.take_front(Body.find("/* neverd.entry:"));
      // `memset` where the Windows prototypes are in the build.
      EXPECT_TRUE(Body.contains("_4065C3("));
      EXPECT_FALSE(Body.contains("unknown return value"));
    }
  }
}

TEST(WindowsEHModesCorpus, Win32ImportStubsLeaveTheApiDeclared) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/clang-cl/x86/native/gs/o0/"
                     "abi-probe/seh_probe-clang-cl-x86-native-gs-o0.exe";
  auto Source = decompileToSource(Input, 120, {}, false, "c");
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  StringRef C(*Source);
  const auto Decl =
      C.find("extern __attribute__((stdcall)) void RaiseException(");
  const auto Stub = C.find("void RaiseException_");
  const auto Call = C.find("    RaiseException(");
  ASSERT_NE(Decl, StringRef::npos);
  ASSERT_NE(Stub, StringRef::npos);
  ASSERT_NE(Call, StringRef::npos);
  EXPECT_LT(Decl, Call);
  EXPECT_LT(Decl, Stub);
  EXPECT_EQ(C.count("extern __attribute__((stdcall)) void RaiseException("),
            1u);
}

TEST(WindowsEHModesCorpus, Win32CallbacksReadTheirSavedFrame) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/clang-cl/x86/native/gs/o0/"
                     "abi-probe/cxx_eh_probe-clang-cl-x86-native-gs-o0.exe";
  for (bool LLVMC : {false, true}) {
    auto Source = decompileToSource(Input, 120, {}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    for (StringRef Name : {"sub_401180", "sub_40119F"}) {
      SCOPED_TRACE(Name.str());
      const size_t At =
          Source->find(Name.str() + (LLVMC ? "() {" : "(void) {"));
      ASSERT_NE(At, std::string::npos);
      StringRef Body = StringRef(*Source).substr(At).split("\n}").first;
      EXPECT_TRUE(Body.contains("__builtin_frame_address(1)"));
      EXPECT_FALSE(Body.contains("no recovered"));
      EXPECT_FALSE(Body.contains("incoming register has no definition"));
      // The first callback has an actual UD2 on its null edge.
      if (LLVMC && Name == "sub_401180")
        EXPECT_TRUE(Body.contains("__builtin_trap();"));
    }
  }
}

// MSVC ARM at /Od makes an empty `__except` a lone branch to the code after
// the try, as the try's normal exit is: folding leaves the handler's block no
// statement of its own.  Its arm resumes there, through the handler's label
// where it jumps at all, which the code it branches to then carries.
TEST(WindowsEHModesCorpus, ARMEmptyExceptHandlersKeepTheirLabels) {
  for (const char *Program :
       {"corpus/windows-eh/msvc/arm/native/gs/o0/windows-seh-tests/"
        "xcpt4-msvc-arm-native-gs-o0.exe",
        "corpus/windows-eh/msvc/arm/native/no-gs/o0/windows-seh-tests/"
        "xcpt4-msvc-arm-native-no-gs-o0.exe",
        "corpus/windows-eh/msvc/vs2019/arm/native/gs/o0/windows-seh-tests/"
        "xcpt4-msvc-arm-native-gs-o0.exe",
        "corpus/windows-eh/msvc/vs2019/arm/native/no-gs/o0/windows-seh-tests/"
        "xcpt4-msvc-arm-native-no-gs-o0.exe"}) {
    SCOPED_TRACE(Program);
    auto Source = decompileToSource(
        std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / Program,
        /*TimeoutSeconds=*/240);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    // Source mode indents labels inside structured arms. A definition in
    // another function cannot satisfy a jump in this one.
    const std::regex Label(R"(\n[ \t]*(L_[0-9A-F]+):)");
    const std::regex Goto("goto (L_[0-9A-F]+);");
    SmallVector<StringRef> Functions;
    StringRef(*Source).split(Functions, "/* neverd.entry: ");
    size_t Jumps = 0;
    for (StringRef Function : Functions) {
      std::set<std::string> Labels;
      for (auto It =
               std::cregex_iterator(Function.begin(), Function.end(), Label);
           It != std::cregex_iterator(); ++It)
        Labels.insert((*It)[1].str());
      for (auto It =
               std::cregex_iterator(Function.begin(), Function.end(), Goto);
           It != std::cregex_iterator(); ++It) {
        ++Jumps;
        EXPECT_TRUE(Labels.count((*It)[1].str())) << (*It)[1].str();
      }
    }
    EXPECT_GT(Jumps, 0u);
  }
}

// The inner termination handler stores zero and returns to its invoker.
// Leaving the outer scope still stores ten and returns the parent's result.
TEST(WindowsEHModesCorpus, NestedFinallyReturnsToItsInvoker) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o0/"
                     "windows-seh-tests/xcpt4-msvc-x86-native-gs-o0.exe";
  auto Source = decompileToSource(Input, /*TimeoutSeconds=*/240);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  for (StringRef Name : {"sub_405BC0", "sub_405D40"}) {
    SCOPED_TRACE(Name.str());
    const size_t At = Source->find(Name.str() + "(void) {");
    ASSERT_NE(At, std::string::npos);
    const StringRef Body = StringRef(*Source).substr(At).split("\n}").first;
    const auto [Inner, After] = Body.split("__finally {").second.split('}');
    EXPECT_TRUE(Inner.contains(" = 0;"));
    EXPECT_FALSE(Inner.contains("__builtin_trap")) << Inner.str();
    EXPECT_FALSE(Inner.contains("return"));
    const auto [Outer, Tail] = After.split("__finally {").second.split('}');
    EXPECT_TRUE(Outer.contains(" = 10;"));
    EXPECT_TRUE(Tail.contains("return "));
  }
}

// The normal finally subroutines zero EAX before returning to a loop.
// Both backedges must supply the switch input after the body is copied.
TEST(WindowsEHModesCorpus, RegistrationFinallyKeepsTheNormalResult) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o2/"
                     "windows-seh-tests/xcpt4-msvc-x86-native-gs-o2.exe";
  auto Source = decompileToSource(Input, 240, {}, true);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  for (StringRef Name : {"sub_405050", "sub_4051C0"}) {
    SCOPED_TRACE(Name.str());
    const size_t At = Source->find(Name.str() + "() {");
    ASSERT_NE(At, std::string::npos);
    StringRef Body = StringRef(*Source).substr(At).split("\n}").first;
    EXPECT_TRUE(Body.contains("__finally"));
    EXPECT_TRUE(Body.contains("switch (EAX_"));
    EXPECT_FALSE(Body.contains("no recovered machine state"));
  }
}

// The direct C++ frame can install its registration before or after the
// reservation. The runtime resumes on the saved stack, including after a
// nested catch. The caller supplies only the stack argument in either case.
TEST(WindowsEHModesCorpus, DirectCxxReservationIsNotAnECXArgument) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/vs2019/x86/native";
  for (const bool GS : {false, true}) {
    const auto Input = Root / (GS ? "gs" : "no-gs") / "o0/abi-probe" /
                       (GS ? "cxx_eh_probe-msvc-x86-native-gs-o0.exe"
                           : "cxx_eh_probe-msvc-x86-native-no-gs-o0.exe");
    SCOPED_TRACE(Input.string());
    for (const bool LLVMC : {false, true}) {
      auto Source = decompileToSource(Input, 120, {}, LLVMC);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      StringRef Text(*Source);
      EXPECT_TRUE(Text.contains("sub_4011B0(7);"));
      EXPECT_TRUE(Text.contains(GS ? "sub_401340();" : "sub_401330();"));
      EXPECT_TRUE(Text.contains(GS ? "sub_4013F0(0xD);" : "sub_4013E0(0xD);"));
      EXPECT_TRUE(Text.contains(GS ? "sub_4014D0();" : "sub_4014A0();"));
      // A selected caller asks the signature reader about these functions.
      // It has no catch continuation bodies to use as parameter evidence.
      const std::array<StringRef, 1> Select{GS ? "--func=0x4014d0"
                                               : "--func=0x4014a0"};
      auto Single = decompileToSource(Input, 120, Select, LLVMC);
      ASSERT_TRUE(static_cast<bool>(Single)) << toString(Single.takeError());
      const StringRef Caller(*Single);
      EXPECT_TRUE(Caller.contains(" = sub_4011B0(7);"));
      EXPECT_TRUE(
          Caller.contains(GS ? " = sub_401340();" : " = sub_401330();"));
      EXPECT_TRUE(
          Caller.contains(GS ? " = sub_4013F0(0xD);" : " = sub_4013E0(0xD);"));
      EXPECT_FALSE(Caller.contains("no recovered"));
    }
  }
}

// No INT3 padding separates the next parent from the preceding catch.
// The fixed frame has no scope-table store. Its saved ESP goes via EAX.
TEST(WindowsEHModesCorpus, Win32CxxFramesStartAfterThePreviousCatch) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/clang-cl/x86/native/gs/o0/abi-probe/"
                     "cxx_eh_probe-clang-cl-x86-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  for (bool BrokenLink : {false, true}) {
    SCOPED_TRACE(BrokenLink);
    std::string Bytes = (*File)->getBuffer().str();
    if (BrokenLink) {
      const StringRef Prefix(
          "\xC7\x45\xEC\xE0\x16\x40\x00\x64\x8B\x0D\x00\x00\x00\x00"
          "\x89\x4D\xE8\x64\xA3",
          19);
      const size_t Pos = StringRef(Bytes).find(Prefix);
      ASSERT_NE(Pos, StringRef::npos);
      ASSERT_EQ(StringRef(Bytes).rfind(Prefix), Pos);
      Bytes[Pos + 16] = '\xE4'; // Save the previous link outside the node.
    }
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-cxx-frames", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    auto Reader = Loader::create(Path.str().str());
    ASSERT_TRUE(Reader);
    auto Image = Reader->load(Path.str().str());
    ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
    for (va_t Entry : {0x4010D0, 0x4012D0, 0x4013A0}) {
      SCOPED_TRACE(Entry);
      const auto *Func = Image->ExceptionMetadata.findFunctionEntry(Entry);
      if (BrokenLink && Entry == 0x4012D0) {
        EXPECT_FALSE(Func && Func->Registration &&
                     Func->Registration->ChainInstallVA);
        continue;
      }
      ASSERT_NE(Func, nullptr);
      ASSERT_TRUE(Func->Cxx && Func->Registration);
      EXPECT_EQ(Func->Registration->RegistrationOffset, -24);
      EXPECT_EQ(Func->Registration->TryLevelOffset, -16);
      EXPECT_TRUE(
          coff_loader::getCheckedX86CxxHandlerPointerSource(*Image, *Func));
    }
  }
}

// Both frontends must close the whole parent, including the second
// continuation of the inner catch and the unwind-only destructor.
TEST(WindowsEHModesCorpus, Win32CxxNestedReferenceContinuations) {
  const auto Root =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / "corpus/windows-eh";
  struct Case {
    const char *Path;
    StringRef Nested, Rethrow, Buffered;
  };
  for (const auto &C : {Case{"msvc/vs2019/x86/native/gs/o0/abi-probe/"
                             "cxx_eh_probe-msvc-x86-native-gs-o0.exe",
                             " sub_4011B0(", " sub_401340(", " sub_4013F0("},
                        Case{"clang-cl/x86/native/gs/o2/abi-probe/"
                             "cxx_eh_probe-clang-cl-x86-native-gs-o2.exe",
                             " sub_401080(", " sub_401210(", " sub_4012C0("},
                        Case{"clang-cl/x86/native/gs/o0/abi-probe/"
                             "cxx_eh_probe-clang-cl-x86-native-gs-o0.exe",
                             " sub_4010D0(", " sub_4012D0(", " sub_4013A0("}}) {
    const auto Input = Root / C.Path;
    SCOPED_TRACE(Input.string());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      auto Source = decompileToSource(Input, 120, {}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      StringRef Text(*Source);
      auto Body = [&](StringRef Name) {
        auto S = Text.split(Name).second;
        while (!S.empty() && !S.split('\n').first.ends_with(" {"))
          S = S.split(Name).second;
        return S.split("\n}\n").first;
      };
      auto Nested = Body(C.Nested);
      auto Rethrow = Body(C.Rethrow);
      auto Buffered = Body(C.Buffered);
      for (auto B : {Nested, Rethrow, Buffered}) {
        EXPECT_FALSE(B.contains("no recovered"));
        EXPECT_FALSE(B.contains("__builtin_trap"));
        EXPECT_FALSE(B.contains("/* unwind cleanup */"));
        EXPECT_TRUE(B.contains("throw eh_type_"));
      }
      EXPECT_EQ(Nested.count("catch (const eh_type_"), 2u);
      EXPECT_TRUE(Nested.contains("catch (...)"));
      EXPECT_TRUE(Nested.contains("eh_cleanup eh_local_"));
      EXPECT_TRUE(Nested.contains(" : eh_type_"));
      EXPECT_EQ(Rethrow.count("catch (const eh_type_"), 2u);
      EXPECT_TRUE(Rethrow.contains("throw;"));
      EXPECT_TRUE(Buffered.contains("eh_cleanup eh_local_"));
      EXPECT_TRUE(Buffered.contains("volatile uint8_t"));
      EXPECT_TRUE(Buffered.contains("const uint8_t eh_read_"));
    }
  }
}

// Execute the three emitted definitions with the storage containing the
// original cleanup counter at 0x4050B0. The early return runs both ordinary
// destructors. The nested throw runs one on unwind and one on return.
TEST(WindowsEHModesCorpus, Win32CxxClosedTransfersRunAsC) {
  if (!sys::findProgramByName("clang"))
    GTEST_SKIP() << "clang is required to run the emitted C";
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o0/abi-probe/"
                     "cxx_eh_probe-msvc-x86-native-gs-o0.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source = decompileToSource(Input, 120, {}, LLVM, "c");
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    std::string Program = "#include <stdint.h>\n";
    Program +=
        LLVM ? "_Alignas(4) uint8_t unk_400000[0x50b4];\n"
               "#define COUNT (*(volatile uint32_t *)(unk_400000 + 0x50b0))\n"
             : "struct { _Alignas(4) uint8_t b[0xb4]; } g_405000_bytes;\n"
               "#define COUNT (*(volatile uint32_t *)(g_405000_bytes.b + "
               "0xb0))\n";
    for (StringRef Name : {"sub_4011B0", "sub_401340", "sub_4013F0"}) {
      const std::regex Definition("\nu?int32_t " + Name.str() +
                                  R"(\([^()]*\) \{[\s\S]*?\n\}\n)");
      std::smatch Match;
      ASSERT_TRUE(std::regex_search(*Source, Match, Definition)) << Name.str();
      Program += Match.str();
    }
    if (!LLVM)
      EXPECT_FALSE(StringRef(Program).contains("throw eh_type_"));
    Program += R"(
int main(void) {
  if ((uint32_t)sub_4011B0(5) != (uint32_t)-100 || COUNT != 11) return 1;
  if (sub_4011B0(7) != 42 || COUNT != 11) return 2;
  if (sub_401340() != 42 || COUNT != 11) return 3;
  if (sub_4013F0(13) != 42 || COUNT != 111) return 4;
  if (sub_4013F0(255) != 42 || COUNT != 211) return 5;
  return 0;
}
)";
    for (StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Program, {Level});
  }
}

TEST(WindowsEHModesCorpus, Win32CxxChecksReservedCallWords) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/clang-cl/x86/native/gs/o0/abi-probe/"
                     "cxx_eh_probe-clang-cl-x86-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  // Change the constructor argument, the adjustment after ret 4, or the
  // destination of the descriptor store (overwriting the object address).
  constexpr StringLiteral Call = StringLiteral::withInnerNUL(
      "\x89\xE0\xC7\x00\x2A\x00\x00\x00\x8D\x4D\xE0\x89\x4D\xD8"
      "\xE8\xBE\x01\x00\x00\x83\xEC\x04\x8B\x4D\xD8\xC7\x45\xF0"
      "\x01\x00\x00\x00\x89\xE0\x89\x08\xC7\x40\x04");
  const size_t Pos = (*File)->getBuffer().find(Call);
  ASSERT_NE(Pos, StringRef::npos);
  ASSERT_EQ((*File)->getBuffer().rfind(Call), Pos);
  for (auto [Offset, Replacement] :
       {std::pair{4, 57}, std::pair{21, 8}, std::pair{38, 0}}) {
    SCOPED_TRACE(Offset);
    std::string Bytes = (*File)->getBuffer().str();
    Bytes[Pos + Offset] = char(Replacement);
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-cxx-words", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      auto Source =
          decompileToSource(Path.str().str(), 120, {"--func=0x4012D0"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      StringRef Text(*Source);
      EXPECT_EQ(Text.contains("throw eh_type_"), Offset == 4);
      EXPECT_EQ(Text.contains("{57u};"), Offset == 4);
    }
  }
}

// Vary the constructor input, then the unwind helper's operation. A changed
// value is data. A new side effect needs its own proof.
TEST(WindowsEHModesCorpus, Win32CxxRejectsChangedCleanup) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o0/abi-probe/"
                     "cxx_eh_probe-msvc-x86-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  for (bool ChangedCleanup : {false, true}) {
    std::string Bytes = (*File)->getBuffer().str();
    const StringRef Pattern = ChangedCleanup
                                  ? StringRef("\x8B\x4D\xFC\x03\x01\xA3")
                                  : StringRef("\x6A\x1F\x8D\x4D\xE8");
    const size_t Pos = StringRef(Bytes).find(Pattern);
    ASSERT_NE(Pos, StringRef::npos);
    ASSERT_EQ(StringRef(Bytes).rfind(Pattern), Pos);
    Bytes[Pos + (ChangedCleanup ? 3 : 1)] = ChangedCleanup ? '\x2B' : '\x17';
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-cxx-unwind", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      auto Source =
          decompileToSource(Path.str().str(), 120, {"--func=0x4011B0"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const StringRef Text(*Source);
      EXPECT_EQ(Text.contains("eh_cleanup eh_local_"), !ChangedCleanup);
      EXPECT_EQ(Text.contains("{23u};"), !ChangedCleanup);
      if (LLVM)
        EXPECT_EQ(Text.contains("const uint32_t eh_thrown_"), !ChangedCleanup);
    }
  }
}

// The filters compute dispositions, but returning out of the outer
// termination handler in these three tests does not produce an EAX value.
TEST(WindowsEHModesCorpus, Win32FiltersDoNotGiveTheParentAResult) {
  const auto Image = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o2/"
                     "windows-seh-tests/xcpt4-msvc-x86-native-gs-o2.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source = decompileToSource(Image, 120, {}, LLVM, "c");
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    for (StringRef Name : {"sub_4043A0", "sub_404600", "sub_404730"}) {
      SCOPED_TRACE(Name.str());
      const std::regex Definition("\\nvoid " + Name.str() +
                                  R"(\([^;\n]*\) \{\n)");
      std::smatch Start;
      ASSERT_TRUE(std::regex_search(*Source, Start, Definition));
      const auto Body =
          StringRef(*Source).substr(Start.position()).split("\n}").first;
      EXPECT_EQ(Body.count("__finally"), 2u) << Body.str();
      EXPECT_EQ(Body.count("__except"), 2u) << Body.str();
      EXPECT_FALSE(Body.contains("__builtin_trap")) << Body.str();
    }
  }
}

// _setjmp3 captures FS:[0] for __CxxLongjmpUnwind. The source registration
// has to be installed before that call and unlinked on the ordinary exit.
TEST(WindowsEHModesCorpus, Win32CxxJumpKeepsTheRegistrationItCaptures) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/vs2019/x86/native";
  for (auto [Image, Entry] :
       {std::pair{"gs/o2/windows-seh-tests/xcpt4-msvc-x86-native-gs-o2.exe",
                  "0x4057F0"},
        std::pair{
            "no-gs/o0/windows-seh-tests/xcpt4-msvc-x86-native-no-gs-o0.exe",
            "0x406A40"}}) {
    SCOPED_TRACE(Image);
    auto Source = decompileToSource(Root / Image, 120, {}, false, "c");
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const auto Marker = std::string("/* neverd.entry: ") + Entry + " */";
    const auto Body =
        StringRef(*Source).split(Marker).second.split("\n}\n").first;
    const auto Capture = Body.find("_setjmp3(");
    ASSERT_NE(Capture, StringRef::npos) << Body.str();
    const auto Store = "neverd_mem_store_fs_";
    EXPECT_TRUE(Body.take_front(Capture).contains(Store)) << Body.str();
    EXPECT_TRUE(Body.drop_front(Capture).contains(Store)) << Body.str();
    EXPECT_TRUE(Body.contains("_longjmpex(")) << Body.str();
  }
}

// The optimized cdecl wrapper passes &arg2 directly to a helper.
// Changing either the address or its destination invalidates the list.
TEST(WindowsEHModesCorpus, Win32CxxStderrForwardsAllWords) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o2/abi-probe/"
                     "cxx_eh_probe-msvc-x86-native-gs-o2.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Pattern("\x8D\x44\x24\x0C\x50\x6A\0\xFF\x74\x24\x10"
                          "\xFF\x74\x24\x10\xE8",
                          16);
  const auto Pos = (*File)->getBuffer().find(Pattern);
  ASSERT_NE(Pos, StringRef::npos);
  ASSERT_EQ(Pos, (*File)->getBuffer().rfind(Pattern));
  for (unsigned Offset : {0u, 3u, 10u}) {
    SCOPED_TRACE(Offset);
    std::string Bytes = (*File)->getBuffer().str();
    if (Offset)
      Bytes[Pos + Offset] ^= 4;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-list", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      auto Source = decompileToSource(Path.str().str(), 120, {}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      StringRef Text(*Source);
      auto Tail = Text.split("__acrt_iob_func(2)").second;
      auto Call = Tail.split("sub_4013A0(").second.split(");").first;
      ASSERT_FALSE(Call.empty());
      // Changing the LEA leaves two fixed parameters. Redirecting the
      // format load to [esp+20] reads a third fixed word, but neither
      // change proves a va_list for the remaining three arguments.
      const unsigned Words = Offset == 0 ? 6 : Offset == 3 ? 2 : 3;
      EXPECT_EQ(Call.count(',') + 1, Words);
      EXPECT_EQ(Text.contains(".var_18 = arg5;"), Offset == 0);
      if (!Offset)
        EXPECT_FALSE(Call.contains("no recovered"));
    }
  }
}

TEST(WindowsEHModesCorpus, DirectCxxReservationNeedsTheEntirePrefix) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o0/abi-probe/"
                     "cxx_eh_probe-msvc-x86-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  // Replace one load by a read of the reserved word, make the overwrite
  // partial, or redirect the cookie store into SavedESP. Never execute
  // these malformed copies.
  for (auto [From, To] :
       {std::pair{StringRef("\xA1\x04\x50\x40\0\x33\xC5\x89\x45\xEC", 10),
                  StringRef("\x8B\x45\xF0\x90\x90\x33\xC5\x89\x45\xEC")},
        std::pair{StringRef("\x89\x65\xF0\x6A\x40"),
                  StringRef("\x88\x65\xF0\x6A\x40")},
        std::pair{StringRef("\x89\x45\xEC\x53\x56\x57\x50"),
                  StringRef("\x89\x45\xF0\x53\x56\x57\x50")}}) {
    std::string Bytes = (*File)->getBuffer().str();
    size_t At = StringRef(Bytes).find(From);
    ASSERT_EQ(From.size(), To.size());
    ASSERT_NE(At, StringRef::npos);
    ASSERT_EQ(StringRef(Bytes).rfind(From), At);
    Bytes.replace(At, From.size(), To.str());
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-cxx-stack", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    auto Source = decompileToSource(Path.str().str());
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    EXPECT_TRUE(
        StringRef(*Source).contains("sub_4013F0(int32_t arg0, int32_t arg1)"));
    const std::array<StringRef, 1> Select{"--func=0x4014d0"};
    for (bool LLVMC : {false, true}) {
      SCOPED_TRACE(LLVMC);
      auto Single = decompileToSource(Path.str().str(), 120, Select, LLVMC);
      ASSERT_TRUE(static_cast<bool>(Single)) << toString(Single.takeError());
      const auto Args =
          StringRef(*Single).split(" = sub_4013F0(").second.split(");").first;
      EXPECT_TRUE(Args.contains("no recovered"));
      EXPECT_TRUE(Args.ends_with(", 0xD"));
    }
  }
}

// A masked byte store cannot change the two frame words the normal
// finally call skips reloading. The handler must bypass the normal
// path's join copies after it updates the returned register.
TEST(WindowsEHModesCorpus, RegistrationFinallyAfterFrameFill) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/no-gs/o2/"
                     "abi-probe/seh_probe-msvc-x86-native-no-gs-o2.exe";
  auto Source = decompileToSource(Input, 240, {}, true);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  StringRef Text(*Source);
  const size_t At = Text.find("sub_4010E0(uint32_t arg0) {");
  ASSERT_NE(At, StringRef::npos);
  const StringRef Body = Text.substr(At).split("\n}\n").first;
  EXPECT_FALSE(Body.contains("no recovered"));
  EXPECT_TRUE(Body.contains("RaiseException("));
  EXPECT_TRUE(Body.contains("__finally"));
  ASSERT_TRUE(Body.contains("__except"));
  const auto Handler = Body.split("__except").second.split('}').first;
  EXPECT_TRUE(Handler.contains("goto ")) << Handler.str();
}

// An inner try in a finally needs its own pad on unwind as well as a
// normal copy. The optimized function also calls one cleanup with the
// previous call's EAX instead of the word the runtime entry reloads.
TEST(WindowsEHModesCorpus, RegistrationInteriorCallKeepsProducer) {
  for (StringRef Version : {"vs2019", "vs2026", ""}) {
    SCOPED_TRACE(Version.str());
    const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                       "corpus/windows-eh/msvc" / Version.str() /
                       "x86/native/no-gs/o2/windows-seh-tests/"
                       "xcpt4-msvc-x86-native-no-gs-o2.exe";
    auto ImageLoader = Loader::create(Input);
    ASSERT_NE(ImageLoader, nullptr);
    auto Image = ImageLoader->load(Input);
    ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
    Decoder Dec;
    ASSERT_TRUE(Dec.init(Arch::X86));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    auto Low = Builder.build(
        *Image, Dec, Version == "vs2019" ? 0x4014B0 : 0x4014C0, "registration");
    ASSERT_TRUE(Low.RegistrationStates && Low.RegistrationStates->Display);
    const auto &Facts = *Low.RegistrationStates->Display;
    bool Found = false;
    for (const auto &[Address, Binding] : Facts.BoundInteriorCalls) {
      EXPECT_FALSE(Facts.InteriorCalls.count(Address));
      if (!Binding.CallResult)
        continue;
      EXPECT_LT(Binding.ValueAt, Address);
      EXPECT_GE(Binding.Reload, Binding.Handler);
      const auto *Pred = Low.blockFor(Binding.ValueAt);
      ASSERT_NE(Pred, nullptr);
      if (llvm::any_of(Pred->Ops, [&](const LowOp &Op) {
            return Op.Addr == Binding.ValueAt && Op.Opcode == NdOp::CALL &&
                   Op.NumInputs && Op.Inputs[0].isConst() &&
                   Op.Inputs[0].Offset == 0x4011B0;
          }))
        Found = true;
    }
    EXPECT_TRUE(Found);
  }
}

TEST(WindowsEHModesCorpus, RegistrationFilterPrivateStack) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/clang-cl/x86/native/gs";
  const auto Probe =
      Root / "o0/abi-probe/seh_probe-clang-cl-x86-native-gs-o0.exe";
  auto Check = [](const std::filesystem::path &Input, StringRef Name,
                  bool Private) {
    SCOPED_TRACE(Input.string());
    auto Source = decompileToSource(Input, 240, {}, true);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const auto Body =
        StringRef(*Source)
            .split((Name + "(void* exception_pointers, void* frame) {").str())
            .second.split("\n}\n")
            .first;
    ASSERT_FALSE(Body.empty());
    EXPECT_TRUE(Body.contains("= exception_pointers;"));
    EXPECT_TRUE(Body.contains("*(uint32_t *)"));
    EXPECT_EQ(Body.contains("no recovered"), !Private);
    if (Private)
      EXPECT_EQ(Body.count("    *(uint32_t *)"), 1u);
  };
  Check(Probe, "sub_4010A0_seh_filter_4199008", true);
  Check(Root / "o2/abi-probe/seh_probe-clang-cl-x86-native-gs-o2.exe",
        "sub_401060_seh_filter_4198960", true);
  Check(
      Root /
          "o2/windows-seh-tests/nested_collided-clang-cl-x86-native-gs-o2.exe",
      "sub_4010F0_seh_filter_4198784", true);

  // The pushed register is immaterial when the word is fully overwritten.
  // Conversely a missing argument, a read below the reservation and a write
  // to the return address must never be justified by the parent's frame.
  auto File = MemoryBuffer::getFile(Probe.string());
  ASSERT_TRUE(File);
  const auto Original = (*File)->getBuffer();
  const StringRef Prefix("\x55\x89\xe5\x50\x89\xe8\x8b\x00\xba", 9);
  const size_t At = Original.find(Prefix);
  ASSERT_NE(At, StringRef::npos);
  ASSERT_EQ(Original.substr(At + 35, 3), StringRef("\x89\x04\x24", 3));
  enum class Result { Private, MissingArgument, Rejected };
  const auto Changed = [&](StringRef Push, StringRef Pass, Result Expected) {
    SCOPED_TRACE(static_cast<int>(Expected));
    auto Bytes = Original.str();
    Bytes.replace(At + 3, 1, Push.str());
    Bytes.replace(At + 35, 3, Pass.str());
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-filter-stack", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    if (Expected != Result::Rejected) {
      Check(Path.str().str(), "sub_4010A0_seh_filter_4199008",
            Expected == Result::Private);
      return;
    }
    auto Source = decompileToSource(Path.str().str(), 240, {}, true);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef Code(*Source);
    EXPECT_FALSE(Code.contains("sub_4010A0_seh_filter_4199008("));
    const auto Parent =
        Code.split("sub_4010A0(uint32_t arg0) {").second.split("\n}\n").first;
    EXPECT_TRUE(Parent.contains("neverd.seh: not lowered"));
  };
  Changed("\x51", "\x89\x04\x24", Result::Private);         // push ecx
  Changed("\x50", "\x8b\x45\xfc", Result::MissingArgument); // no argument store
  Changed("\x50", "\x8b\x45\xf4", Result::Rejected);        // read [ebp - 12]
  Changed("\x50", "\x89\x45\x04", Result::Rejected);        // write [ebp + 4]
}

TEST(WindowsEHModesCorpus, ObservedStoreAcrossPointerRoundTrip) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o0/abi-probe/"
                     "cxx_eh_probe-msvc-x86-native-gs-o0.exe";
  auto Source = decompileToSource(Input, 240, {}, true);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  const auto Body =
      StringRef(*Source)
          .split("neverd_startup_sub_4016E8(uint32_t neverd_startup_reg) {")
          .second.split("\n}\n")
          .first;
  // The store and exit use the very same word. Both are defined, even if
  // the reporter returns before main has assigned its result.
  SmallVector<StringRef> Pieces;
  Body.split(Pieces, " exit(");
  unsigned Results = 0, Entered = 0;
  for (size_t I = 1; I < Pieces.size(); ++I) {
    StringRef Word = Pieces[I].split(");").first;
    Word = Word.substr(Word.rfind(')') + 1);
    const auto Stored = Pieces[I - 1].rtrim().rsplit('\n').second;
    EXPECT_TRUE(Stored.ends_with((" = " + Word + ";").str())) << Stored.str();
    Results += Word.starts_with("ESI_");
    Entered += Word == "v0";
  }
  EXPECT_EQ(Results, 1u);
  EXPECT_EQ(Entered, 1u);
  EXPECT_TRUE(Body.contains("v0 = ((uint32_t)neverd_startup_reg);"));
  EXPECT_FALSE(Body.contains("_known"));
}

TEST(WindowsEHModesCorpus, RegistrationFilterKeepsInactiveLevelAsData) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/no-gs/o2/"
                     "windows-seh-tests/xcpt4-msvc-x86-native-no-gs-o2.exe";
  auto Source = decompileToSource(Input, 240);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  // The ordinary store before RaiseException also happens to be -1.
  // The filter must continue execution. Leaving the slot at zero would
  // propagate the exception out of the program.
  const auto Try =
      StringRef(*Source).split("test3...").second.split("__try {").second;
  const auto Body = Try.split("RaiseException(");
  ASSERT_FALSE(Body.second.empty());
  EXPECT_TRUE(Body.first.contains("stack_storage->var_m8 = 0xFFFFFFFF;"));
  EXPECT_TRUE(Body.second.split("test4...")
                  .first.contains("__except ((int32_t)stack_storage->var_m8)"));
}

TEST(WindowsEHModesCorpus, RegistrationContinuationPreservesCallerRegisters) {
  for (bool GS : {false, true}) {
    const std::string Mode = GS ? "gs" : "no-gs";
    const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                       "corpus/windows-eh/msvc/vs2019/x86/native" / Mode /
                       "o2/windows-seh-tests" /
                       ("xcpt4-msvc-x86-native-" + Mode + "-o2.exe");
    auto Source = decompileToSource(Input, 240);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef Text(*Source);
    // Test81 and Test88 resume with an empty handler before a cleanup.
    // The next call in their caller still needs its nonvolatile registers.
    const StringRef Save =
        "__asm__ volatile (\"\" ::: \"esi\", \"edi\", \"ebx\");";
    for (StringRef Function :
         {GS ? "sub_405130" : "sub_404F50", GS ? "sub_405650" : "sub_4053F0"}) {
      const StringRef Body = Text.split((Function + "(void* arg0) {").str())
                                 .second.split("\n}")
                                 .first;
      ASSERT_TRUE(Body.contains("__except (EXCEPTION_EXECUTE_HANDLER)"));
      ASSERT_TRUE(Body.contains("__finally"));
      EXPECT_TRUE(Body.split("__try {").first.contains(Save)) << Function.str();
    }
    EXPECT_EQ(Text.count(Save), 2u);
  }
}

TEST(WindowsEHModesCorpus, RegistrationCaptureUsesTheParentsLiveLevel) {
  for (bool GS : {false, true}) {
    SCOPED_TRACE(GS);
    const std::string Mode = GS ? "gs" : "no-gs";
    for (const std::string Opt : {"o0", "o2"}) {
      SCOPED_TRACE(Opt);
      const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                         "corpus/windows-eh/msvc/vs2019/x86/native" / Mode /
                         Opt / "windows-seh-tests" /
                         ("xcpt4-msvc-x86-native-" + Mode + "-" + Opt + ".exe");
      auto Source = decompileToSource(Input, 240);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const StringRef Text(*Source);
      const auto Main = Text.split("test20...").second.split("test27...").first;
      ASSERT_TRUE(Main.contains("test23..."));
      EXPECT_EQ(
          Main.count(GS ? "__neverd_eh4_setjmp(" : "__neverd_eh3_setjmp("), 7u);
      EXPECT_FALSE(Main.contains("_setjmp3("));
      EXPECT_TRUE(Main.contains("__neverd_eh_resume_jump("));
      EXPECT_EQ(Text.count("static void __stdcall __neverd_parent_unwind("),
                1u);
      // The C++ registration in Test90 has a different unwind callback.
      EXPECT_TRUE(Text.contains("_setjmp3((int32_t *)&stack_storage."));
      // Test19 always returns from a cleanup. The void helpers under an
      // outer exception filter can return from their conditional cleanups
      // too, even when the original handler has a merged return register.
      // One that leaves a `__try` which may fault by itself holds its values.
      const StringRef Out = "if (__neverd_seh_save(__neverd_seh_state, 0)) ";
      EXPECT_EQ(
          Text.count((Out + "return;").str()) +
              Text.count((Out + "{ __neverd_seh_hold(); return; }").str()),
          10u);
      // Two more unused helpers are present in unoptimized images. A
      // transfer back inside the protected body needs no once flag.
      EXPECT_EQ(Text.count("if (!__neverd_seh_cleaned) {"),
                Opt == "o2" ? 3u : 5u);
      EXPECT_FALSE(Text.split("test1...")
                       .second.split("test19...")
                       .first.contains("__neverd_seh_cleaned"));
      // The filters in void parents must still yield their own decisions.
      // Losing a merged EAX leaves a call to an undefined interior label.
      EXPECT_FALSE(Text.contains("(GetExceptionInformation()))"));
      EXPECT_TRUE(
          Text.contains("__neverd_seh_restore(__neverd_seh_state, 1);"));
    }
  }
}

TEST(WindowsEHModesCorpus, RegistrationFinallyInsideFinally) {
  for (StringRef Version : {"vs2019", "vs2026", ""}) {
    SCOPED_TRACE(Version.str());
    for (bool GS : {false, true}) {
      SCOPED_TRACE(GS);
      for (bool Optimized : {false, true}) {
        SCOPED_TRACE(Optimized);
        const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                          "corpus/windows-eh/msvc" / Version.str() /
                          "x86/native";
        const std::string Mode = GS ? "gs" : "no-gs";
        const std::string Opt = Optimized ? "o2" : "o0";
        const auto Input =
            Root / Mode / Opt / "windows-seh-tests" /
            ("xcpt4-msvc-x86-native-" + Mode + "-" + Opt + ".exe");
        auto Source = decompileToSource(Input, 240, {}, true);
        ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
        StringRef Text(*Source);
        const bool Older = Version == "vs2019";
        const StringRef Main = GS ? (Optimized ? "sub_401530"
                                     : Older   ? "sub_4015F0"
                                               : "sub_4015E0")
                                  : (!Optimized ? "sub_401580"
                                     : Older    ? "sub_4014B0"
                                                : "sub_4014C0");
        const size_t At = Text.find((Main + "() {").str());
        ASSERT_NE(At, StringRef::npos);
        const StringRef Body = Text.substr(At).split("\n}\n").first;
        EXPECT_FALSE(Body.contains("no recovered"));
        EXPECT_FALSE(Body.contains("neverd.seh: not lowered"));
        EXPECT_TRUE(Body.contains("__except"));
        EXPECT_TRUE(Body.contains("__finally"));
        // Both the store and the outlined read must use the parent's frame.
        EXPECT_EQ(Body.split("__try {").first.count(
                      "volatile unsigned char seh_inner_normal"),
                  3u);
        EXPECT_FALSE(Body.split("__try {").second.contains(
            "volatile unsigned char seh_inner_normal"));
        EXPECT_EQ(Body.count("if (!seh_inner_normal"), 3u);
        EXPECT_EQ(
            Body.count(GS ? "__neverd_eh4_setjmp(" : "__neverd_eh3_setjmp("),
            7u);
        EXPECT_FALSE(Body.contains(GS ? "__neverd_eh3_setjmp("
                                      : "__neverd_eh4_setjmp("));
        EXPECT_EQ(Text.count("static void __stdcall __neverd_parent_unwind("),
                  1u);
        EXPECT_TRUE(Text.contains("local[0] = local[6] + 16;"));
        EXPECT_TRUE(Text.contains("__neverd_current_level()"));
        // The C++ longjmp belongs to another personality and keeps its
        // callback.
        EXPECT_EQ(Text.count("(uint32_t)(void*)__CxxLongjmpUnwind,"), 1u);
        if (Optimized && GS) {
          EXPECT_TRUE(Text.contains(
              R"(__asm__ volatile ("" ::: "esi", "edi", "ebx"))"));
          EXPECT_TRUE(Text.contains(" = __neverd_seh_load32("));
          EXPECT_FALSE(Body.contains("__neverd_seh_load32"));
          const auto Filter =
              Text.split("void sub_401270(uint32_t arg0, uint32_t arg1) {")
                  .second.split("\n}\n")
                  .first;
          ASSERT_TRUE(Filter.contains("sub_401270_seh_filter_"));
          // This manually aligned frame is a pointer. Even with compact
          // names the filter must take the address of the parent's store.
          const auto Store = Filter.split("->var_m30 = arg0;");
          ASSERT_FALSE(Store.second.empty());
          const auto Frame = Store.first.rsplit(' ').second;
          ASSERT_FALSE(Frame.empty());
          EXPECT_TRUE(Store.first.contains(("*const " + Frame + " = ").str()));
          EXPECT_TRUE(
              Store.second.contains((", &" + Frame + "->var_m30))").str()));
          EXPECT_FALSE(Filter.contains(", &var_m30))"));
        }
        if (Optimized && !GS) {
          // The ordinary cleanup increments the call's EAX. The runtime
          // path reloads the frame instead, even if the callee overwrote it.
          auto Parts = Body.split(" = sub_4011B0(");
          ASSERT_FALSE(Parts.second.empty());
          const auto Result = Parts.first.rsplit(' ').second;
          ASSERT_FALSE(Result.empty());
          EXPECT_TRUE(
              Parts.second.contains((" = (" + Result + " + 1);").str()));
        }
      }
    }
  }
}

TEST(WindowsEHModesCorpus, Win32AlignedCleanupSavesTheCallersRegisters) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/vs2019/x86/native";
  for (bool GS : {false, true}) {
    SCOPED_TRACE(GS);
    const std::string Mode = GS ? "gs" : "no-gs";
    const auto Input = Root / Mode / "o0/windows-seh-tests" /
                       ("xcpt4-msvc-x86-native-" + Mode + "-o0.exe");
    // Test81 returns from an access violation. Test82 reuses the pointer
    // the caller held in EDI across that call.
    const StringRef Select = GS ? "--func=0x405CA0" : "--func=0x405A70";
    auto Source = decompileToSource(Input, 120, {Select, "--no-opt"}, true);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const auto Text = StringRef(*Source);
    EXPECT_TRUE(Text.contains("__except (EXCEPTION_EXECUTE_HANDLER)"));
    EXPECT_TRUE(Text.contains("__finally {"));
    EXPECT_TRUE(Text.contains("frame0->var_m20"));
    EXPECT_TRUE(Text.contains("((uintptr_t)__neverd_frame + 15)"));
    EXPECT_TRUE(Text.split("__try {").first.contains(
        R"(__asm__ volatile ("" ::: "esi", "edi", "ebx"))"));
  }
}

TEST(WindowsEHModesCorpus, Win32CallerOwnedRegistrationFrame) {
  const auto Root =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / "corpus/windows-eh";
  const auto Input = Root / "clang-cl/x86/native/gs/o0/abi-probe/"
                            "cxx_eh_probe-clang-cl-x86-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  std::string Bytes = (*File)->getBuffer().str();
  // The handler must reference the very word the frame setup read.
  const StringRef Args("\x68\x23\x18\x40\0\x68\xc0\x40\x40\0\xe8", 11);
  const size_t At = StringRef(Bytes).find(Args);
  ASSERT_NE(At, StringRef::npos);
  Bytes[At + 6] = static_cast<char>(0xc4);
  SmallString<128> Path;
  int FD;
  ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-eh4", "exe", FD, Path));
  FileRemover Remove(Path);
  raw_fd_ostream OS(FD, true);
  OS << Bytes;
  OS.close();
  ASSERT_FALSE(OS.has_error());
  for (bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC);
    auto Source = decompileToSource(Input, 240, {}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef Text(*Source);
    EXPECT_TRUE(Text.contains("pushl $_neverd_handler4_sub_402510"));
    EXPECT_TRUE(Text.contains(".safeseh _neverd_handler4_sub_402510"));
    EXPECT_TRUE(Text.contains("movl %esp, -24(%ebp)"));
    EXPECT_TRUE(Text.contains("calll __except_handler4_common"));
    auto Different = decompileToSource(Path.str().str(), 240, {}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Different))
        << toString(Different.takeError());
    EXPECT_FALSE(StringRef(*Different).contains("neverd_handler4_sub_402510"));
  }
}

TEST(WindowsEHModesCorpus, Win32ReadModifyWriteChecksAddressOnce) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/vs2019/x86/native/gs/o2/windows-seh-tests/"
      "xcpt4-msvc-x86-native-gs-o2.exe";
  // Use a different frame word on the exceptional path so that the
  // pointer at the join still needs a guard on the normal path.
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  auto Bytes = (*File)->getBuffer().str();
  constexpr size_t Peer = 0x400 + 0x3a07 - 0x1000;
  ASSERT_EQ(StringRef(Bytes).substr(Peer, 3), StringRef("\x8b\x75\x18", 3));
  Bytes[Peer + 2] = 0x1c;
  SmallString<128> Path;
  int FD;
  ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-rmw", "exe", FD, Path));
  FileRemover Remove(Path);
  raw_fd_ostream OS(FD, true);
  OS << Bytes;
  OS.close();
  ASSERT_FALSE(OS.has_error());
  auto Source = decompileToSource(Path.str().str(), 240);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  for (StringRef Site : {"0x403A5C", "0x403AFB"}) {
    const auto Marker = ("no recovered semantics at " + Site).str();
    const StringRef Text(*Source);
    ASSERT_EQ(Text.count(Marker), 1u);
    const auto Read = Text.split(Marker).first.rsplit('\n').second;
    EXPECT_TRUE(Read.contains("= *(uint32_t *)"));
    EXPECT_TRUE(Read.contains("_known ?"));
  }
}

// The feature query has one ABI result, but its caller records the
// actual ECX and EDX as well. Keep the save in one instruction sequence
// before a C prologue can repurpose the other registers.
TEST(WindowsEHModesCorpus, Win32ContextReportPreservesObservedRegisters) {
  const auto Root =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / "corpus/windows-eh";
  const auto Direct = Root / "clang-cl/x86/native/gs/o0/abi-probe/"
                             "cxx_eh_probe-clang-cl-x86-native-gs-o0.exe";
  const auto Split = Root / "msvc/vs2019/x86/native/gs/o0/windows-seh-tests/"
                            "nested_collided-msvc-x86-native-gs-o0.exe";
  for (bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC);
    auto Source = decompileToSource(Direct, 240, {}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef Text(*Source);
    EXPECT_EQ(Text.count("pushfl\\n\\tpushal"), 3u);
    EXPECT_EQ(Text.count("eax[-2] = saved[5]"), 3u);
    EXPECT_EQ(Text.count("eax[-5] = saved[0]"), 3u);
    EXPECT_EQ(Text.count("calll _IsProcessorFeaturePresent@4"), 4u);
    EXPECT_TRUE(Text.contains("if (frame[3] > 14) --frame[3];"));
    if (LLVMC) {
      // The original entry forwards ESI before the C prologue. Neither
      // the pre-registration exit nor the protected exit needs a trap.
      EXPECT_TRUE(Text.contains("jmp neverd_startup_sub_401C74"));
      const auto Body =
          Text.split("neverd_startup_sub_401C74(uint32_t neverd_startup_reg) {")
              .second.split("\n}\n")
              .first;
      EXPECT_TRUE(Body.contains(" = ((uint32_t)neverd_startup_reg);"));
      EXPECT_TRUE(Body.contains("exit(v0);"));
      EXPECT_FALSE(Body.contains("_known"));
      EXPECT_TRUE(Body.contains("exit(ESI_"));
      EXPECT_FALSE(Body.contains("exit((ESI_"));
    }
    auto Pair = decompileToSource(Split, 240, {}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Pair)) << toString(Pair.takeError());
    EXPECT_TRUE(StringRef(*Pair).contains("jmp _sub_4020B0"));
    EXPECT_TRUE(StringRef(*Pair).contains("neverd_context_sub_4020B0"));
    // Clang calls a library at -O0 for an atomic access it finds not aligned
    // by its type, and a volatile one of a known object is atomic here.
    EXPECT_TRUE(StringRef(*Pair).contains("frame[-2] = cookie[0];"));
    EXPECT_FALSE(StringRef(*Pair).contains(" = *(const volatile word *)"));
  }

  auto Unoptimized = decompileToSource(Split, 240, {"--no-opt"}, true);
  ASSERT_TRUE(static_cast<bool>(Unoptimized))
      << toString(Unoptimized.takeError());
  EXPECT_TRUE(StringRef(*Unoptimized).contains("jmp _sub_4020B0"));
  EXPECT_TRUE(StringRef(*Unoptimized).contains("neverd_context_sub_4020B0"));

  // A different register at the first context store invalidates the
  // contract, even if the other two reports in the file still match.
  auto File = MemoryBuffer::getFile(Direct.string());
  ASSERT_TRUE(File);
  std::string Bytes = (*File)->getBuffer().str();
  const StringRef Stores("\xA3\x48\x42\x40\0\x89\x0D\x44\x42\x40\0", 11);
  const size_t At = StringRef(Bytes).find(Stores);
  ASSERT_NE(At, StringRef::npos);
  Bytes[At + 6] = 0x15; // Store EDX instead of ECX.
  SmallString<128> Path;
  int FD;
  ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-context", "exe", FD, Path));
  FileRemover Remove(Path);
  raw_fd_ostream OS(FD, true);
  OS << Bytes;
  OS.close();
  ASSERT_FALSE(OS.has_error());
  for (bool LLVMC : {false, true}) {
    auto Source = decompileToSource(Path.str().str(), 240, {}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef Text(*Source);
    EXPECT_FALSE(Text.contains("neverd_context_sub_401836"));
    EXPECT_TRUE(Text.contains("neverd_context_sub_401906"));
  }
}

// A different report saves all six GPRs after clearing the stack-based
// CONTEXT. The helper's single write is needed even in a selected body.
TEST(WindowsEHModesCorpus, Win32StackReportPreservesMemsetResult) {
  const auto Root =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / "corpus/windows-eh";
  for (bool EBX : {false, true}) {
    const auto Input =
        Root / (EBX ? "msvc/vs2019/x86/native/gs/o0/abi-probe/"
                      "cxx_eh_probe-msvc-x86-native-gs-o0.exe"
                    : "clang-cl/x86/native/gs/o0/abi-probe/"
                      "cxx_eh_probe-clang-cl-x86-native-gs-o0.exe");
    SCOPED_TRACE(Input.string());
    const StringRef Function = EBX ? "sub_40208B(" : "sub_402342(";
    const StringRef Local = EBX ? "3: andl $0, _" : "3: movl $0, _";
    const std::array<StringRef, 1> Select{EBX ? "--func=0x40208b"
                                              : "--func=0x402342"};
    for (bool LLVMC : {false, true}) {
      SCOPED_TRACE(LLVMC);
      auto Source = decompileToSource(Input, 240, {}, LLVMC);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      auto Alone = decompileToSource(Input, 240, Select, LLVMC);
      ASSERT_TRUE(static_cast<bool>(Alone)) << toString(Alone.takeError());
      for (StringRef Text : {StringRef(*Source), StringRef(*Alone)}) {
        EXPECT_TRUE(Text.contains(Local));
        EXPECT_TRUE(Text.contains("movl %ecx, -0x278(%ebp)"));
        EXPECT_TRUE(Text.contains("movl %edx, -0x27c(%ebp)"));
        EXPECT_TRUE(Text.contains("calll _UnhandledExceptionFilter@4"));
      }
      EXPECT_TRUE(StringRef(*Alone).contains(Function));
      EXPECT_TRUE(StringRef(*Alone).contains("extern uint8_t unk_400000[];"));
      EXPECT_FALSE(StringRef(*Alone).contains("no recovered"));
    }
    // Changing the first volatile register store or the imported routine
    // leaves the source diagnostic in place. Never execute the copies.
    auto File = MemoryBuffer::getFile(Input.string());
    ASSERT_TRUE(File);
    for (bool ChangeImport : {false, true}) {
      auto Bytes = (*File)->getBuffer().str();
      const StringRef Needle = ChangeImport
                                   ? StringRef("memset\0", 7)
                                   : StringRef("\x89\x8d\x88\xfd\xff\xff", 6);
      const auto At = StringRef(Bytes).find(Needle);
      ASSERT_NE(At, StringRef::npos);
      if (ChangeImport)
        Bytes[At] = 'X';
      else
        Bytes[At + 2] = static_cast<char>(0x8c);
      SmallString<128> Path;
      int FD;
      ASSERT_FALSE(
          sys::fs::createTemporaryFile("neverd-stack-report", "exe", FD, Path));
      FileRemover Remove(Path);
      raw_fd_ostream OS(FD, true);
      OS << Bytes;
      OS.close();
      ASSERT_FALSE(OS.has_error());
      auto Source = decompileToSource(Path.str().str(), 240, Select, true);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      EXPECT_FALSE(StringRef(*Source).contains(Local));
      EXPECT_TRUE(StringRef(*Source).contains("no recovered"));
    }
  }
}

// A pushed ECX reserves the local which receives the result of a
// four-argument import. It must not propagate through two callers.
TEST(WindowsEHModesCorpus, ImportResultInitializesAWin32Local) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/vs2026/x86/native/gs/o0/windows-seh-tests/"
      "xframe_eh_exe-msvc-x86-native-gs-o0.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source = decompileToSource(Input, 240, {}, LLVM);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    StringRef Text(*Source);
    for (StringRef Name : {"sub_401B40", "sub_401E40"}) {
      const std::string Signature = Name.str() + (LLVM ? "() {" : "(void) {");
      ASSERT_TRUE(Text.contains(Signature)) << Signature;
    }
    EXPECT_TRUE(Text.contains("sub_401B40();"));
    EXPECT_TRUE(Text.contains("return sub_401E40();"));
    EXPECT_TRUE(Text.contains("VirtualAlloc("));
    EXPECT_FALSE(Text.contains("sub_401E40((__builtin_trap"));
  }
}

// One arm of a finally only reads a narrow view of the incoming argument,
// then returns the entire X0. The other arm defines its own result.
TEST(WindowsEHModesCorpus, AArch64FinallyReturnsUnmodifiedX0) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/clang-cl/aarch64/native/gs/o0/"
      "windows-seh-tests/xcpt4-clang-cl-aarch64-native-gs-o0.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source = decompileToSource(Input, 240, {}, LLVM);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    StringRef Text(*Source);
    for (StringRef Name : {"sub_140004A48", "sub_14000622C"}) {
      const std::string Signature =
          Name.str() + (LLVM ? "(uint64_t arg0," : "(int64_t arg0,");
      const size_t At = Text.rfind(Signature);
      ASSERT_NE(At, StringRef::npos) << Signature;
      const StringRef Body = Text.substr(At).split("\n}\n").first;
      ASSERT_TRUE(Body.split('\n').first.ends_with(") {"));
      EXPECT_TRUE(Body.contains("return "));
      EXPECT_FALSE(Body.contains("no recovered")) << Body.str();
    }
  }
}

// A call proved not to return ends immediately before a runtime cleanup
// with a switch. The old fallthrough must not seed another try level.
TEST(WindowsEHModesCorpus, RegistrationFinallyAfterTerminatingCall) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/no-gs/o2/"
                     "windows-seh-tests/xcpt4-msvc-x86-native-no-gs-o2.exe";
  auto Source = decompileToSource(Input, 240, {}, true);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  StringRef Text(*Source);
  const size_t At = Text.find("sub_405640(uint32_t arg0) {");
  ASSERT_NE(At, StringRef::npos);
  const StringRef Body = Text.substr(At).split("\n}\n").first;
  EXPECT_FALSE(Body.contains("no recovered"));
  const auto [Before, Cleanup] = Body.split("__finally {");
  EXPECT_TRUE(Before.contains("sub_405620("));
  EXPECT_TRUE(Before.contains("__builtin_unreachable"));
  const auto [Switch, Handler] = Cleanup.split("__except");
  EXPECT_TRUE(Switch.contains("switch ("));
  EXPECT_TRUE(Switch.contains("case 5"));
  EXPECT_TRUE(Handler.contains("return "));
}

// The normal finally returns the low half of a multiplication. The outer
// exception handler computes a different product on its own path.
TEST(WindowsEHModesCorpus, RegistrationFinallyReturnsTheClonedWord) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/vs2019/x86/native/no-gs/o0/"
      "windows-seh-tests/xframe_eh_dll-msvc-x86-native-no-gs-o0.dll";
  auto Source = decompileToSource(Input, 240, {}, true);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  StringRef Text(*Source);
  const size_t At = Text.find("sub_10001070(uint32_t arg0, uint32_t arg1) {");
  ASSERT_NE(At, StringRef::npos);
  const StringRef Body = Text.substr(At).split("\n}").first;
  EXPECT_TRUE(Body.contains("__finally"));
  EXPECT_TRUE(Body.contains("__except"));
  EXPECT_TRUE(Body.contains("0xB, 0)"));
  EXPECT_TRUE(Body.contains("0x1D, 0)"));
  EXPECT_TRUE(Body.contains("return EAX_"));
  EXPECT_FALSE(Body.contains("no recovered machine state"));
}

enum class NativeTargetRecord : uint8_t {
  FH4,
  GSWrappedCxx,
  X86EH4Registration,
  ArmCxx,
};

struct NativeClassificationCase {
  ArtifactSelector Selector;
  NativeTargetRecord TargetRecord;
  std::vector<WindowsEHNativeSourceReason> ExpectedReasons;
  size_t ExpectedEligibleRecords = 0;
};

Arch expectedArch(StringRef Architecture) {
  if (Architecture == "x86")
    return Arch::X86;
  if (Architecture == "x86_64")
    return Arch::X64;
  if (Architecture == "arm")
    return Arch::ARM;
  if (Architecture == "aarch64")
    return Arch::AArch64;
  return Arch::Unknown;
}

bool isTargetRecord(const ExceptionFunction &Function,
                    NativeTargetRecord Target) {
  switch (Target) {
  case NativeTargetRecord::FH4:
    return Function.Kind == RuntimeFunctionKind::Primary && Function.Cxx &&
           Function.Personality == ExceptionPersonality::CxxFrameHandler4 &&
           Function.Cxx->NativeEncoding == CxxExceptionInfo::Encoding::FH4;
  case NativeTargetRecord::GSWrappedCxx:
    return Function.Kind == RuntimeFunctionKind::Primary && Function.Cxx &&
           Function.GSCookie && isGSWrappedPersonality(Function.Personality);
  case NativeTargetRecord::X86EH4Registration:
    return Function.Kind == RuntimeFunctionKind::Primary &&
           Function.model() == ExceptionModel::WindowsRegistration &&
           Function.Encoding == ExceptionEncoding::X86ScopeTableEH4 &&
           Function.Registration.has_value();
  case NativeTargetRecord::ArmCxx:
    return Function.Kind == RuntimeFunctionKind::Primary &&
           Function.ParseStatus != ExceptionParseStatus::Malformed &&
           Function.Cxx && isCxxPersonality(Function.Personality);
  }
  return false;
}

TEST(WindowsEHModesCorpus, PinsTargetedNativeSourceClassificationReasons) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());

  const std::array<NativeClassificationCase, 5> Cases{{
      {{"cxx_eh_probe", "msvc", "x86_64", "fh4", false, "o2"},
       NativeTargetRecord::FH4,
       {WindowsEHNativeSourceReason::InvalidCxxStateGraph,
        WindowsEHNativeSourceReason::UnsupportedCxxFlags}},
      {{"cxx_eh_probe", "msvc", "x86_64", "fh3", true, "o0"},
       NativeTargetRecord::GSWrappedCxx,
       {WindowsEHNativeSourceReason::GSWrappedPersonality}},
      {{"seh_probe", "msvc", "x86", "native", true, "o2"},
       NativeTargetRecord::X86EH4Registration,
       {WindowsEHNativeSourceReason::Eligible},
       4},
      {{"cxx_eh_probe", "msvc", "arm", "native", true, "o0"},
       NativeTargetRecord::ArmCxx,
       {WindowsEHNativeSourceReason::UnsupportedArchitecture}},
      {{"cxx_eh_probe", "msvc", "aarch64", "native", true, "o0"},
       NativeTargetRecord::ArmCxx,
       {WindowsEHNativeSourceReason::UnsupportedCxxSeparated,
        WindowsEHNativeSourceReason::UnsupportedCxxCatchFunclet,
        WindowsEHNativeSourceReason::UnsupportedArchitecture}},
  }};

  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);
  for (const NativeClassificationCase &TestCase : Cases) {
    SCOPED_TRACE((TestCase.Selector.Toolchain + "/" +
                  TestCase.Selector.Architecture + "/" +
                  TestCase.Selector.CxxFormat + "/" + TestCase.Selector.Name)
                     .str());
    auto ExpectationOrErr = selectUnique(*ExpectationsOrErr, TestCase.Selector);
    ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
        << toString(ExpectationOrErr.takeError());

    const std::filesystem::path ArtifactPath =
        CorpusRoot / (*ExpectationOrErr)->Path;
    std::unique_ptr<Loader> ImageLoader = Loader::create(ArtifactPath);
    ASSERT_NE(ImageLoader, nullptr);
    auto ImageOrErr = ImageLoader->load(ArtifactPath);
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << toString(ImageOrErr.takeError());
    EXPECT_EQ(ImageOrErr->Format, BinaryFormat::COFF);
    EXPECT_EQ(ImageOrErr->Arch, expectedArch(TestCase.Selector.Architecture));

    size_t TargetRecords = 0;
    size_t EligibleRecords = 0;
    std::vector<bool> SawExpectedReason(TestCase.ExpectedReasons.size(), false);
    for (const ExceptionFunction &Function :
         ImageOrErr->ExceptionMetadata.Functions) {
      if (!isTargetRecord(Function, TestCase.TargetRecord))
        continue;
      ++TargetRecords;
      const WindowsEHNativeSourceClassification Classification =
          classifyWindowsEHNativeSource(Function, ImageOrErr->Arch,
                                        ImageOrErr->Format);
      const auto Expected =
          llvm::find(TestCase.ExpectedReasons, Classification.Reason);
      EXPECT_NE(Expected, TestCase.ExpectedReasons.end())
          << "target record was classified as "
          << getWindowsEHNativeSourceReasonName(Classification.Reason);
      if (Expected != TestCase.ExpectedReasons.end())
        SawExpectedReason[std::distance(TestCase.ExpectedReasons.begin(),
                                        Expected)] = true;
      EXPECT_EQ(Classification.canRegenerateLanguageMetadata(),
                Classification.Reason == WindowsEHNativeSourceReason::Eligible);
      if (Classification.canRegenerateLanguageMetadata()) {
        ++EligibleRecords;
        // Two prologues install FS:[0] directly and two call the shared
        // EH4 prologue. All four need a source-owned installation site.
        ASSERT_EQ(TestCase.TargetRecord,
                  NativeTargetRecord::X86EH4Registration);
        ASSERT_TRUE(Function.Registration);
        EXPECT_EQ(Function.Registration->RegistrationOffset, -16);
        EXPECT_EQ(Function.Registration->TryLevelOffset, -4);
        EXPECT_TRUE(
            Function.CodeRange.contains(Function.Registration->ChainInstallVA));
        EXPECT_EQ(Function.Registration->ScopeTableVA, Function.HandlerDataVA);
        EXPECT_EQ(Function.Registration->SeededTryLevel, -2);
        auto MissingInstall = Function;
        MissingInstall.Registration->ChainInstallVA = 0;
        EXPECT_EQ(classifyWindowsEHNativeSource(
                      MissingInstall, ImageOrErr->Arch, ImageOrErr->Format)
                      .Reason,
                  WindowsEHNativeSourceReason::IncompleteRegistrationFrame);
      }
    }
    EXPECT_GT(TargetRecords, 0u) << "no target language record was found";
    EXPECT_EQ(EligibleRecords, TestCase.ExpectedEligibleRecords);
    for (size_t I = 0; I < TestCase.ExpectedReasons.size(); ++I)
      EXPECT_TRUE(SawExpectedReason[I])
          << "no target record was classified as "
          << getWindowsEHNativeSourceReasonName(TestCase.ExpectedReasons[I]);
  }
}

TEST(WindowsEHModesCorpus,
     LoadsRealAArch64NoGSCatchAllWithExactOutputBoundary) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());

  struct AArch64Case {
    ArtifactSelector Selector;
    bool OutputEligible = false;
    WindowsEHNativeSourceReason OutputReason =
        WindowsEHNativeSourceReason::Eligible;
  };
  const std::array<AArch64Case, 4> Cases{{
      {{"xcpt4", "msvc", "aarch64", "native", false, "o0"},
       false,
       WindowsEHNativeSourceReason::UnsupportedSEHScopeGraph},
      {{"xcpt4", "msvc", "aarch64", "native", false, "o2"},
       false,
       WindowsEHNativeSourceReason::UnsupportedSEHScopeGraph},
      {{"xcpt4", "clang-cl", "aarch64", "native", false, "o0"},
       true,
       WindowsEHNativeSourceReason::Eligible},
      {{"xcpt4", "clang-cl", "aarch64", "native", false, "o2"},
       true,
       WindowsEHNativeSourceReason::Eligible},
  }};

  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);
  for (const AArch64Case &TestCase : Cases) {
    const ArtifactSelector &Selector = TestCase.Selector;
    SCOPED_TRACE((Selector.Toolchain + "/" + Selector.Optimization).str());
    auto ExpectationOrErr = selectUnique(*ExpectationsOrErr, Selector);
    ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
        << toString(ExpectationOrErr.takeError());

    const std::filesystem::path ArtifactPath =
        CorpusRoot / (*ExpectationOrErr)->Path;
    std::unique_ptr<Loader> ImageLoader = Loader::create(ArtifactPath);
    ASSERT_NE(ImageLoader, nullptr);
    auto ImageOrErr = ImageLoader->load(ArtifactPath);
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << toString(ImageOrErr.takeError());
    ASSERT_EQ(ImageOrErr->Format, BinaryFormat::COFF);
    ASSERT_EQ(ImageOrErr->Arch, Arch::AArch64);

    size_t ParsedCatchAllRecords = 0;
    size_t IREligibleCatchAllRecords = 0;
    size_t OutputEligibleCatchAllRecords = 0;
    std::string RecordDiagnostics;
    for (const ExceptionFunction &Function :
         ImageOrErr->ExceptionMetadata.Functions) {
      if ((Function.PersonalityVA != 0 || Function.HandlerDataVA != 0) &&
          RecordDiagnostics.size() < 4096) {
        size_t CatchAllScopes = 0;
        size_t FilterScopes = 0;
        size_t FinallyScopes = 0;
        std::string CallbackVAs;
        if (Function.SEH)
          for (const SEHScopeRecord &Scope : Function.SEH->Scopes) {
            CatchAllScopes += Scope.Kind == SEHScopeKind::CatchAll;
            FilterScopes += Scope.Kind == SEHScopeKind::Filter;
            FinallyScopes += Scope.Kind == SEHScopeKind::Finally;
            if (Scope.FilterOrFinallyVA != 0 && CallbackVAs.size() < 160)
              CallbackVAs += " 0x" + llvm::utohexstr(Scope.FilterOrFinallyVA);
          }
        RecordDiagnostics +=
            ("range=0x" + llvm::utohexstr(Function.CodeRange.Begin) +
             " encoding=" + getExceptionEncodingName(Function.Encoding) +
             " status=" + getExceptionParseStatusName(Function.ParseStatus) +
             " personality=" +
             getExceptionPersonalityName(Function.Personality) +
             " name=" + Function.PersonalityName + " handler=0x" +
             llvm::utohexstr(Function.HandlerDataVA) + " scopes=" +
             std::to_string(Function.SEH ? Function.SEH->Scopes.size() : 0) +
             " catch=" + std::to_string(CatchAllScopes) +
             " filter=" + std::to_string(FilterScopes) +
             " finally=" + std::to_string(FinallyScopes) +
             " callbacks=" + CallbackVAs + "\n");
      }
      if (Function.Kind != RuntimeFunctionKind::Primary ||
          Function.Personality != ExceptionPersonality::CSpecificHandler ||
          !Function.SEH || Function.SEH->Scopes.empty() ||
          !llvm::all_of(Function.SEH->Scopes, [](const SEHScopeRecord &Scope) {
            return Scope.Kind == SEHScopeKind::CatchAll;
          }))
        continue;
      ++ParsedCatchAllRecords;

      const WindowsEHNativeSourceClassification IRSource =
          classifyWindowsEHNativeSource(Function, ImageOrErr->Arch,
                                        ImageOrErr->Format,
                                        WindowsEHNativeCapability::IRLowering);
      if (!IRSource.canLowerNativeIR())
        continue;
      ++IREligibleCatchAllRecords;
      EXPECT_EQ(IRSource.Model, WindowsEHNativeSourceModel::SEH);
      EXPECT_EQ(IRSource.Reason, WindowsEHNativeSourceReason::Eligible);
      EXPECT_FALSE(Function.GSCookie.has_value());
      EXPECT_TRUE(
          llvm::all_of(Function.SEH->Scopes, [](const SEHScopeRecord &Scope) {
            return Scope.Kind == SEHScopeKind::CatchAll;
          }));

      const WindowsEHNativeSourceClassification PatchSource =
          classifyWindowsEHNativeSource(Function, ImageOrErr->Arch,
                                        ImageOrErr->Format,
                                        WindowsEHNativeCapability::OutputPatch);
      if (PatchSource.canPatchOutput())
        ++OutputEligibleCatchAllRecords;
      EXPECT_EQ(PatchSource.canPatchOutput(), TestCase.OutputEligible)
          << RecordDiagnostics;
      EXPECT_EQ(PatchSource.Reason, TestCase.OutputReason)
          << "output classification was "
          << getWindowsEHNativeSourceReasonName(PatchSource.Reason) << '\n'
          << RecordDiagnostics;

      if (!TestCase.OutputEligible)
        continue;
      ASSERT_EQ(Function.SEH->Scopes.size(), 1u);
      const SEHScopeRecord &Scope = Function.SEH->Scopes.front();
      ASSERT_EQ(Scope.GuardedRange.End & 3u, 1u)
          << "the pinned clang-cl artifact no longer exercises the legacy "
             "ARM64 end spelling";
      const std::optional<ExceptionAddressRange> SemanticRange =
          getSemanticSEHGuardedRange(Scope, ImageOrErr->Arch,
                                     Function.CodeRange);
      ASSERT_TRUE(SemanticRange.has_value());
      ASSERT_EQ(SemanticRange->End, Scope.GuardedRange.End + 3);

      Decoder Dec;
      ASSERT_TRUE(Dec.init(Arch::AArch64));
      CFGBuilder Builder;
      LowFunc Low = Builder.build(
          *ImageOrErr, Dec, Function.CodeRange.Begin,
          "corpus_aarch64_seh_" + llvm::utohexstr(Function.CodeRange.Begin));
      ASSERT_TRUE(Low.ExceptionMetadata.has_value());
      bool SawSemanticEnd = false;
      bool SawUnprotectedSuccessor = false;
      for (const LowBlock &Block : Low.Blocks) {
        const ExceptionAddressRange BlockRange{Block.StartAddr, Block.EndAddr};
        if (!BlockRange.isValid())
          continue;
        if (SemanticRange->overlaps(BlockRange)) {
          EXPECT_TRUE(SemanticRange->contains(BlockRange));
          EXPECT_TRUE(llvm::any_of(
              Block.ExceptionalSuccs, [&](const ExceptionalEdge &Edge) {
                return Edge.singleContext() &&
                       Edge.singleContext()->RegionIndex == 0 &&
                       Edge.Kind == ExceptionalEdgeKind::SEHHandler &&
                       Edge.TargetVA == Scope.HandlerVA;
              }));
        }
        SawSemanticEnd |= Block.EndAddr == SemanticRange->End;
        if (Block.StartAddr == SemanticRange->End) {
          SawUnprotectedSuccessor = true;
          EXPECT_FALSE(llvm::any_of(
              Block.ExceptionalSuccs, [](const ExceptionalEdge &Edge) {
                return Edge.singleContext() &&
                       Edge.singleContext()->RegionIndex == 0 &&
                       Edge.Kind == ExceptionalEdgeKind::SEHHandler;
              }));
        }
      }
      EXPECT_TRUE(SawSemanticEnd);
      EXPECT_TRUE(SawUnprotectedSuccessor);

      LowToMedConverter Converter;
      Converter.setBinaryImage(&*ImageOrErr);
      MedFunc Med = Converter.convert(Low, Arch::AArch64, BinaryFormat::COFF);
      EXPECT_TRUE(llvm::any_of(Med.Blocks, [&](const MedBlock &Block) {
        return Block.EndAddr == SemanticRange->End;
      }));

      std::vector<std::pair<va_t, std::string>> Imports;
      for (const auto &[Address, Name] : ImageOrErr->getImportAddressNames())
        Imports.emplace_back(Address, Name);
      llvm::LLVMContext Context;
      // The focused module owns only this one real function.  Supplying the
      // complete image here would also request whole-image data-pointer
      // relocation proofs for unrelated functions that the focused module
      // deliberately does not declare.  Low/Med recovery above still used the
      // real image, and the patch plan below authenticates the resulting IR
      // against that complete source image.
      auto Module = MedLLVMEmitter().emit(
          {Med}, Context, "real-legacy-aarch64-seh", Arch::AArch64, Imports,
          nullptr, BinaryFormat::COFF);
      ASSERT_NE(Module, nullptr);
      ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
      llvm::Function *Lifted = Module->getFunction(Med.Name);
      ASSERT_NE(Lifted, nullptr);
      EXPECT_NE(Lifted->getMetadata(windows_eh_md::NativeAttachment), nullptr);
      EXPECT_TRUE(llvm::any_of(*Lifted, [](const llvm::BasicBlock &Block) {
        return llvm::any_of(Block, [](const llvm::Instruction &Instruction) {
          return llvm::isa<llvm::InvokeInst>(Instruction);
        });
      }));
      auto Plan = planCOFFExceptionPatch(*Module, *ImageOrErr, Arch::AArch64);
      ASSERT_TRUE(static_cast<bool>(Plan)) << llvm::toString(Plan.takeError());
    }
    EXPECT_EQ(ParsedCatchAllRecords, 1u)
        << "loader found no ARM64 catch-all SEH scope\n"
        << RecordDiagnostics;
    EXPECT_EQ(IREligibleCatchAllRecords, 1u)
        << "parsed ARM64 catch-all record did not pass the IR gate\n"
        << RecordDiagnostics;
    EXPECT_EQ(OutputEligibleCatchAllRecords, TestCase.OutputEligible ? 1u : 0u)
        << "ARM64 output boundary did not match the pinned source shape\n"
        << RecordDiagnostics;
  }
}

/// The definition of the function at \p Entry in \p Output, from its
/// `neverd.entry` comment through its closing brace, or empty.
std::string definitionOf(StringRef Output, StringRef Entry) {
  const size_t Start = Output.find(("/* neverd.entry: " + Entry + " */").str());
  if (Start == StringRef::npos)
    return {};
  const size_t Open = Output.find(") {\n", Start);
  if (Open == StringRef::npos)
    return {};
  int Depth = 0;
  for (size_t I = Open + 2; I < Output.size(); ++I) {
    if (Output[I] == '{')
      ++Depth;
    else if (Output[I] == '}' && --Depth == 0)
      return Output.slice(Start, I + 1).str();
  }
  return {};
}

size_t occurrencesIn(StringRef Text, StringRef Needle) {
  size_t Count = 0;
  for (size_t At = Text.find(Needle); At != StringRef::npos;
       At = Text.find(Needle, At + 1))
    ++Count;
  return Count;
}

// xcpt4u.c's eret:
//   __try { __try { foo1(Status); } __except (Status filter) {
//       *Counter += 1; return; } } __finally { *Counter += 1; }
// The return calls _local_unwind, which runs the finally handler once and
// resumes at the epilogue; MSVC also copies the finally after the try for the
// normal path. Each path must add one per source increment it passes: the
// arm's own, then the finally's, which only the clause may run on that path.
TEST(WindowsEHModesCorpus, LocalUnwindReturnRunsTheFinallyOnceInTheClause) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  auto ExpectationOrErr = selectUnique(
      *ExpectationsOrErr, {"xcpt4", "msvc", "x86_64", "fh4", true, "o0"});
  ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
      << toString(ExpectationOrErr.takeError());
  auto OutputOrErr =
      decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                        (*ExpectationOrErr)->Path);
  ASSERT_TRUE(static_cast<bool>(OutputOrErr))
      << toString(OutputOrErr.takeError());
  const std::string Eret = definitionOf(*OutputOrErr, "0x1400011E0");
  ASSERT_FALSE(Eret.empty());
  // No runtime call or code address stands for the jump.
  EXPECT_EQ(Eret.find("_local_unwind"), std::string::npos) << Eret;
  EXPECT_EQ(Eret.find("0x140001230"), std::string::npos) << Eret;
  // Nor does the handler run as an explicit call: the clause runs it.
  EXPECT_EQ(Eret.find("sub_1400069E9("), std::string::npos) << Eret;
  const size_t Except = Eret.find("} __except (");
  const size_t Finally = Eret.find("} __finally {");
  const size_t Guard = Eret.find("if (AbnormalTermination())", Finally);
  ASSERT_NE(Except, std::string::npos) << Eret;
  ASSERT_NE(Finally, std::string::npos) << Eret;
  ASSERT_NE(Guard, std::string::npos) << Eret;
  const size_t After = Eret.find("\n    }\n", Guard);
  ASSERT_NE(After, std::string::npos) << Eret;
  // The arm leaves both tries by a jump, an abnormal termination in C.
  const StringRef Arm = StringRef(Eret).slice(Except, Finally);
  EXPECT_TRUE(Arm.contains("goto ") || Arm.contains("return")) << Eret;
  // Three increments, one each: the arm's, the clause's for the arm's
  // return, and the normal path's copy after the try.
  const StringRef Clause = StringRef(Eret).slice(Finally, After);
  const StringRef Normal = StringRef(Eret).substr(After);
  EXPECT_EQ(occurrencesIn(Arm, " + 1;"), 1u) << Eret;
  EXPECT_EQ(occurrencesIn(Clause, " + 1;"), 1u) << Eret;
  EXPECT_EQ(occurrencesIn(Normal, " + 1;"), 1u) << Eret;
}

// The CRT passes a leaf callback which has no .pdata entry. The address
// passed to the consumer must identify that function in both selections.
TEST(WindowsEHModesCorpus, Arm64CallbackArgumentNamesItsLeaf) {
  auto Expectations = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(Expectations))
      << toString(Expectations.takeError());
  auto Artifact = selectUnique(
      *Expectations, {"seh_probe", "msvc", "aarch64", "native", true, "o0"});
  ASSERT_TRUE(static_cast<bool>(Artifact)) << toString(Artifact.takeError());
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / (*Artifact)->Path;
  for (bool Alone : {false, true}) {
    SmallVector<StringRef> Options;
    if (Alone)
      Options.push_back("--func=0x140003A48");
    auto Source = decompileToSource(Input, 120, Options, true);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef Text(*Source);
    EXPECT_FALSE(Text.contains("neverd.not-decompiled"));
    EXPECT_TRUE(Text.contains("sub_140003A48("));
    const size_t Call = Text.rfind("__setusermatherr(");
    ASSERT_NE(Call, StringRef::npos);
    const StringRef Argument = Text.substr(Call).split(';').first;
    // A single-function view uses the original image's absolute VA.
    EXPECT_TRUE(Argument.contains(Alone ? "0x1400045B0" : "sub_1400045B0"))
        << Argument.str();
  }
}

TEST(WindowsEHModesCorpus, Arm64CallbackAndIndirectTailHaveSeparateEntries) {
  auto Expectations = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(Expectations))
      << toString(Expectations.takeError());
  auto Artifact =
      selectUnique(*Expectations, {"xframe_eh_exe", "clang-cl", "aarch64",
                                   "native", true, "o2"});
  ASSERT_TRUE(static_cast<bool>(Artifact)) << toString(Artifact.takeError());
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / (*Artifact)->Path;
  auto Source = decompileToSource(Input, 120, {}, true);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  const StringRef Text(*Source);
  EXPECT_FALSE(Text.contains("neverd.not-decompiled"));
  EXPECT_TRUE(Text.contains("sub_14000118C() {"));
  EXPECT_TRUE(Text.contains("sub_140001304() {"));
  const size_t At = Text.find("sub_140001310() {");
  ASSERT_NE(At, StringRef::npos);
  const StringRef Body = Text.substr(At).split("\n}").first;
  EXPECT_TRUE(Body.contains("sub_14000118C"));
  EXPECT_TRUE(Body.contains("sub_140001304"));
}

TEST(WindowsEHModesCorpus, Arm64StandaloneUnwindRetainsItsFrameInput) {
  auto Expectations = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(Expectations))
      << toString(Expectations.takeError());
  auto Artifact = selectUnique(
      *Expectations, {"xcpt4", "msvc", "aarch64", "native", true, "o2"});
  ASSERT_TRUE(static_cast<bool>(Artifact)) << toString(Artifact.takeError());
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / (*Artifact)->Path;
  for (bool LLVMC : {false, true}) {
    auto Source = decompileToSource(Input, 120, {"--func=0x140005A38"}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef Text(*Source);
    EXPECT_FALSE(Text.contains("neverd.not-decompiled"));
    EXPECT_FALSE(Text.contains("__builtin_trap"));
    EXPECT_TRUE(Text.contains("0x1400028B4"));
    EXPECT_TRUE(Text.contains("_local_unwind("));
    if (LLVMC)
      EXPECT_TRUE(Text.contains("uint64_t parent_X27"));
  }
}

TEST(WindowsEHModesCorpus, Arm64LocalUnwindSharesTheResumeValueOnlyWithExits) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/aarch64/native/gs/o0/"
                     "windows-seh-tests/xcpt4-msvc-aarch64-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  auto Patched = (*File)->getBuffer().str();
  // Replace the last store before the parent's _local_unwind with
  // cbnz x0, epilogue. This additional predecessor returns the argument.
  constexpr size_t Store = 0x400 + 0x4300 - 0x1000;
  ASSERT_EQ(StringRef(Patched).substr(Store, 4),
            StringRef("\x28\x01\x00\xb9", 4));
  Patched.replace(Store, 4, "\x80\x01\x00\xb5", 4);
  SmallString<128> Path;
  int FD;
  ASSERT_FALSE(
      sys::fs::createTemporaryFile("neverd-arm-resume", "exe", FD, Path));
  FileRemover Remove(Path);
  raw_fd_ostream OS(FD, true);
  OS << Patched;
  OS.close();
  ASSERT_FALSE(OS.has_error());
  for (bool LLVM : {false, true}) {
    for (bool ExtraEdge : {false, true}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(ExtraEdge);
      auto Source =
          decompileToSource(ExtraEdge ? Path.str().str() : Input.string(), 120,
                            {"--func=0x1400042C8"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const StringRef Body =
          StringRef(*Source).rsplit(" sub_1400042C8(").second;
      ASSERT_FALSE(Body.empty());
      EXPECT_EQ(Body.count("__finally {"), 2u);
      EXPECT_FALSE(Body.contains("no recovered"));
      EXPECT_EQ(Body.contains("return 0;"), !ExtraEdge);
      if (ExtraEdge) {
        EXPECT_TRUE(Body.contains(" = arg0;"));
        EXPECT_TRUE(Body.contains(LLVM ? "return X0_" : "return v"));
      }
    }
  }
}

// The direct declaration returns FARPROC. The address read from the IAT
// must name the same stdcall import in the 32-bit SDK's import library.
TEST(WindowsEHModesCorpus, Win32FunctionPointerResultUsesTheDecoratedSlot) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/x86/native/gs/o2/"
      "windows-seh-tests/xframe_eh_exe-msvc-x86-native-gs-o2.exe";
  auto Source = decompileToSource(Input, 120);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  const StringRef Text(*Source);
  EXPECT_TRUE(Text.contains("*GetProcAddress("));
  EXPECT_TRUE(Text.contains("__asm__(\"__imp__GetProcAddress@8\")"));
}

TEST(WindowsEHModesCorpus, Win32DllEntryPopsTheLoadersArguments) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/vs2019/x86/native/gs/o2/"
      "windows-seh-tests/xframe_eh_dll-msvc-x86-native-gs-o2.dll";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source = decompileToSource(Input, 120, {}, LLVM, "c");
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef C(*Source);
    // The entry pops twelve bytes with ret 0xc. The exports use cdecl.
    EXPECT_TRUE(C.contains("__attribute__((stdcall)) BOOL sub_1000172B("));
    EXPECT_TRUE(C.contains(" pass_through_dll("));
    EXPECT_FALSE(C.contains("stdcall)) int32_t pass_through_dll("));
  }
}

TEST(WindowsEHModesCorpus, Win32RawEntrySpillsLeaveTheHandlersIntact) {
  const auto Root =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / "corpus/windows-eh";
  const struct {
    const char *Image;
    StringRef Select;
    StringRef Observable;
  } Cases[] = {{"clang-cl/x86/native/gs/o0/abi-probe/"
                "seh_probe-clang-cl-x86-native-gs-o0.exe",
                "--func=0x401290", "var_m8 ="},
               {"msvc/vs2019/x86/native/gs/o2/windows-seh-tests/"
                "xframe_eh_exe-msvc-x86-native-gs-o2.exe",
                "--func=0x401000", "__debugbreak()"},
               {"msvc/vs2019/x86/native/no-gs/o0/windows-seh-tests/"
                "nested_collided-msvc-x86-native-no-gs-o0.exe",
                "--func=0x401180", "__finally {"}};
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.Image);
    auto Source =
        decompileToSource(Root / C.Image, 120, {C.Select, "--no-opt"}, true);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    EXPECT_TRUE(StringRef(*Source).contains(C.Observable));
    EXPECT_FALSE(StringRef(*Source).contains("no recovered"));
  }
}

TEST(WindowsEHModesCorpus, Win32FinallyArgumentsAndIndirectTargetsSurvive) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/vs2019/x86/native/no-gs/o2/"
      "windows-seh-tests/nested_collided-msvc-x86-native-no-gs-o2.exe";
  auto Source = decompileToSource(Input, 120, {"--no-opt"});
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  const StringRef Code(*Source);
  EXPECT_FALSE(Code.contains("incoming register has no definition"));
  // Both sites push three zero words before the exception number. Check
  // the handler itself: the second call, outside this finally, cannot
  // substitute for it. The push words need no extra frame temporaries.
  const auto Handler = Code.split("/* finally handler @ 0x40108C */")
                           .second.split("\n    }")
                           .first;
  EXPECT_TRUE(Handler.contains("RaiseException(0x4001, 0, 0, 0);"));
  EXPECT_EQ(Code.count("RaiseException(0x4001, 0, 0, 0);"), 2u);
  // Both arms read the loader's puts slot, not its on-disk name RVA. The
  // indirect argument keeps the address of the text in the same section.
  EXPECT_EQ(Code.count("= (int32_t)_imp__puts;"), 2u);
  EXPECT_FALSE(
      Code.contains("*(int32_t *)(uintptr_t)(&g_403000_bytes.b[188])"));
  StringRef Words = Code.split("g_403000_bytes = { .w = {").second;
  for (unsigned I = 0; I < 284 / sizeof(uint32_t); ++I)
    Words = Words.split(',').second;
  EXPECT_EQ(Words.split(',').first.trim(), "0x53534150u");
  EXPECT_EQ(Words.split(',').second.split(',').first.trim(), "0x2E4445u");
  EXPECT_EQ(Code.count("))((uint32_t)(uintptr_t)&g_403000_bytes.b[284]"
                       " /* \"PASSED.\" */);"),
            1u);
}

TEST(WindowsEHModesCorpus,
     Win32FinallyLoadsThePreservedPointerBeforeUpdatingIt) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o2/"
                     "windows-seh-tests/xcpt4-msvc-x86-native-gs-o2.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Bytes = (*File)->getBuffer();
  auto Offset = [](unsigned RVA) { return 0x400 + RVA - 0x1000; };
  ASSERT_EQ(Bytes.substr(Offset(0x39df), 3), StringRef("\x8b\x75\x18", 3));
  ASSERT_EQ(Bytes.substr(Offset(0x3a07), 3), StringRef("\x8b\x75\x18", 3));
  ASSERT_EQ(Bytes.substr(Offset(0x39d7), 3), StringRef("\x89\x45\x28", 3));
  // The normal cleanup and the handler both load ESI. Changing the peer
  // or letting the earlier store overlap even one byte breaks the proof.
  for (unsigned RVA : {0u, 0x3a09u, 0x39d9u}) {
    SCOPED_TRACE(RVA);
    auto Patched = Bytes.str();
    if (RVA)
      Patched[Offset(RVA)] = RVA == 0x39d9 ? 0x1b : 0x1c;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-finally-load", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Patched;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    auto Source = decompileToSource(Path.str().str(), 120, {"--func=0x401530"});
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    if (!RVA) {
      const auto FP = StringRef(*Source)
                          .rsplit("test62...")
                          .second.split("test63...")
                          .first;
      EXPECT_EQ(FP.count("= (int32_t)_imp___controlfp_s;"), 3u);
      EXPECT_FALSE(FP.contains("__builtin_trap"));
    }
    const auto Sequence =
        StringRef(*Source).rsplit("test65...").second.split("test68...").first;
    ASSERT_TRUE(Sequence.contains("test66...") &&
                Sequence.contains("test67..."));
    EXPECT_TRUE(StringRef(*Source).contains(
        "__neverd_frame[sizeof(struct frame_401530) + 15]"));
    const auto Nested = Sequence.rsplit("test67...").second;
    ASSERT_EQ(Nested.count("__finally {"), 2u);
    const auto After = Nested.rsplit("__finally {").second;
    const auto Boundary =
        After.find("__asm__ __volatile__(\"\" ::: \"memory\");");
    ASSERT_NE(Boundary, StringRef::npos);
    // The overlapping edit combines the two words in one byte range.
    // The faulting load still reads the word at entry ESP minus 0x58.
    const auto Access =
        RVA == 0x39d9 ? "&stack_storage->var_m5C[4]" : "stack_storage->var_m58";
    EXPECT_TRUE(After.substr(Boundary).contains(Access));
    EXPECT_FALSE(
        Sequence.split("test67...")
            .first.contains("__asm__ __volatile__(\"\" ::: \"memory\");"));
    EXPECT_EQ(Sequence.count("__finally {"), 4u);
    EXPECT_EQ(Sequence.contains("no recovered semantics at 0x403A5C"),
              RVA != 0);
    EXPECT_EQ(Sequence.contains("no recovered semantics at 0x403AFB"),
              RVA != 0);
  }
}

TEST(WindowsEHModesCorpus, Arm64ExceptSeesFrameBeforeClosingPairLoad) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/clang-cl/aarch64/native/gs/o2/"
      "windows-seh-tests/xcpt4-clang-cl-aarch64-native-gs-o2.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const auto Bytes = (*File)->getBuffer();
  constexpr size_t Restore = 0x400 + 0x33e8 - 0x1000;
  constexpr size_t Unwind = 0x4200 + 0x6740 - 0x5000;
  ASSERT_EQ(Bytes.substr(Restore, 4), StringRef("\xfd\x7b\x41\xa9", 4));
  ASSERT_EQ(Bytes.substr(Unwind + 8, 4), StringRef("\xe2\x02\x42\x03", 4));
  ASSERT_EQ(Bytes.substr(Unwind + 28, 4), StringRef("\xe9\x33\0\0", 4));
  // The scope includes the LDP. A different load, a mismatched unwind
  // slot or a scope that continues after the load invalidates the proof.
  for (size_t Edit : {size_t{0}, Restore + 2, Unwind + 10, Unwind + 28}) {
    SCOPED_TRACE(Edit);
    auto Changed = Bytes.str();
    if (Edit)
      Changed[Edit] ^= Edit == Unwind + 28 ? 4 : 1;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-frame-load", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Changed;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    // Check the generated frame offsets before compact stack rendering.
    for (bool LLVMC : {false, true}) {
      SCOPED_TRACE(LLVMC);
      auto Source = decompileToSource(Path.str().str(), 120,
                                      {"--func=0x1400033C0", "--exact"}, LLVMC);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const StringRef Text(*Source);
      // Behind a scope that goes on after the load, nothing proves the frame
      // the filter reads. LLVM C calls no filter with another frame: it
      // prints the function without its scopes.
      const bool NoFrame = LLVMC && Edit == Unwind + 28;
      EXPECT_EQ(Text.count("no recovered"), !Edit || NoFrame ? 0u : 2u);
      EXPECT_EQ(Text.contains("neverd.seh: not lowered"), NoFrame);
      EXPECT_FALSE(Text.contains("llvm_localaddress"));
      if (!Edit) {
        EXPECT_TRUE(
            Text.contains(LLVMC ? "(&frame0) = arg0;" : "var_m30 = arg0;"));
        EXPECT_TRUE(Text.contains(LLVMC ? "(void *)((char *)&frame0 + 16)"
                                        : "var_m28 = (uintptr_t)arg1;"));
      }
    }
  }
}

TEST(WindowsEHModesCorpus, Arm64EmptyCallbackTableDiscardsOnlyUnusedInput) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/clang-cl/aarch64/native/gs/o0/"
      "windows-seh-tests/xframe_eh_dll-clang-cl-aarch64-native-gs-o0.dll";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Bytes = (*File)->getBuffer();
  auto Offset = [](unsigned RVA) { return 0x400 + RVA - 0x1000; };
  ASSERT_EQ(Bytes.substr(Offset(0x4954), 4), StringRef("\x14\xa1\x23\x91", 4));
  ASSERT_EQ(Bytes.substr(Offset(0x3bfc), 4), StringRef("\xe0\x03\x14\x2a", 4));
  // Grow the table, change the branch, or let the next call read X0.
  for (unsigned RVA : {0u, 0x4954u, 0x4964u, 0x3bfcu}) {
    SCOPED_TRACE(RVA);
    auto Patched = Bytes.str();
    if (RVA == 0x4954)
      Patched[Offset(RVA) + 1] += 0x20;
    if (RVA == 0x4964)
      Patched[Offset(RVA)] ^= 1;
    if (RVA == 0x3bfc)
      Patched[Offset(RVA) + 2] = 0;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-arm-table", "dll", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Patched;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      auto Source = decompileToSource(Path.str().str(), 120,
                                      {"--func=0x180003B88"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const StringRef Body =
          StringRef(*Source).rsplit(" sub_180003B88(").second;
      ASSERT_FALSE(Body.empty());
      EXPECT_TRUE(Body.contains("sub_1800040B8("));
      EXPECT_TRUE(Body.contains("sub_180004938("));
      EXPECT_EQ(Body.contains(LLVM ? "sub_180004938(0);"
                                   : "sub_180004938((uint64_t)0);"),
                RVA == 0);
      if (!RVA)
        EXPECT_FALSE(Body.contains("no recovered"));
    }
  }
}

TEST(WindowsEHModesCorpus, Arm64SplitFinallyCoversTheReturningArm) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/vs2026/aarch64/native/gs/o0/"
      "windows-seh-tests/xframe_eh_dll-msvc-aarch64-native-gs-o0.dll";
  auto Source =
      decompileToSource(Input.string(), 120, {"--func=0x180003AD8"}, false);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  const StringRef Body = StringRef(*Source).rsplit(" sub_180003AD8(").second;
  // An exception during either cleanup enters both handlers. The normal
  // release only belongs to the outer scope. The final call is outside both.
  size_t At = 0;
  for (StringRef Marker :
       {"__try {", "sub_180004198(", "__try {", "sub_180004400(",
        "sub_180004058(", "sub_1800049C0(", "sub_1800047B8(", "__finally {",
        "finally handler @ 0x180005188", "sub_180004650(", "sub_180004650(",
        "sub_180004698(", "__finally {", "finally handler @ 0x1800051B0",
        "sub_180004448(", "sub_180004448("}) {
    At = Body.find(Marker, At);
    ASSERT_NE(At, StringRef::npos) << Marker.str() << '\n' << Body.str();
    At += Marker.size();
  }
}

TEST(WindowsEHModesCorpus, Arm64InterlockedRetriesOnlyTheProvedFeatureRead) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/clang-cl/aarch64/native/gs/o0/"
                     "abi-probe/seh_probe-clang-cl-aarch64-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Bytes = (*File)->getBuffer();
  auto Offset = [](unsigned RVA) { return 0x400 + RVA - 0x1000; };
  ASSERT_EQ(Bytes.substr(Offset(0x1734), 4), StringRef("\x10\x52\x40\xb9", 4));
  ASSERT_EQ(Bytes.substr(Offset(0x1ce0), 4), StringRef("\x50\x42\x38\xd5", 4));
  ASSERT_EQ(Bytes.substr(Offset(0x3174), 4), StringRef("\x50\x84\x00\xf9", 4));

  // Change the loaded slot, retry address, saved feature, branch register,
  // exception code or PC update. None can be inferred from the others.
  for (unsigned RVA :
       {0u, 0x1735u, 0x1760u, 0x1d01u, 0x1d04u, 0x3144u, 0x3174u}) {
    SCOPED_TRACE(RVA);
    auto Patched = Bytes.str();
    if (RVA)
      Patched[Offset(RVA)] ^= RVA == 0x1735 || RVA == 0x1d01 ? 4
                              : RVA == 0x3174                ? 1
                                                             : 0x20;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-lse", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Patched;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      auto Source = decompileToSource(Path.str().str(), 120,
                                      {"--func=0x140001730"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const auto Body = StringRef(*Source).rsplit(" sub_140001730(").second;
      ASSERT_FALSE(Body.empty());
      EXPECT_EQ(Body.contains("neverd_aarch64_windows_lse("), !RVA)
          << Body.str();
      EXPECT_EQ(Body.contains("sub_140001CD0("), RVA != 0);
      if (RVA)
        continue;
      EXPECT_TRUE(StringRef(*Source).contains("neverd_abi_aarch64.S"));
      // Publish the in-progress bit before probing. The second store must
      // include the actual feature word, not just the same bit again.
      const auto [Before, After] =
          Body.split(" = neverd_aarch64_windows_lse();");
      const auto Feature = Before.rsplit('\n').second.trim();
      ASSERT_FALSE(Feature.empty()) << Body.str();
      const auto Stores = [LLVM](StringRef Code) {
        return LLVM ? Code.count("__atomic_store(")
                    : Code.count("neverd_mem_store_relaxed_i32(") +
                          Code.count("neverd_mem_store_relaxed_u32(");
      };
      EXPECT_EQ(Stores(Before), 1u);
      EXPECT_EQ(Stores(After), 1u);
      EXPECT_TRUE(After.split(';').first.contains((Feature + " | ").str()))
          << Body.str();
      EXPECT_GE(
          Body.count(LLVM ? "__atomic_load(" : "neverd_mem_load_relaxed_i32("),
          1u);
      EXPECT_TRUE(Body.contains("__atomic_exchange_n("));
      EXPECT_TRUE(Body.contains("__builtin_arm_strex("));
      EXPECT_FALSE(Body.contains("no recovered"));
      // This helper computes the byte address and bit mask before its ADRP.
      auto Bits = decompileToSource(Path.str().str(), 120,
                                    {"--func=0x1400016D0"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Bits)) << toString(Bits.takeError());
      const auto Other = StringRef(*Bits).rsplit(" sub_1400016D0(").second;
      EXPECT_TRUE(Other.contains("neverd_aarch64_windows_lse(")) << Other.str();
      EXPECT_FALSE(Other.contains("sub_140001CD0("));
      EXPECT_FALSE(Other.contains("no recovered"));
    }
  }
}

TEST(WindowsEHModesCorpus, ThumbGuardDoesNotConsumeTheSecondArgumentHome) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/arm/native/gs/o0/abi-probe/"
                     "seh_probe-msvc-arm-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Bytes = (*File)->getBuffer();
  constexpr size_t Text = 0x400;
  // The prologue pushes R0 and R1, then the helper encodes and checks a
  // cookie below them. The caller has just lost R1 to another call. Change
  // the body from LDR R3,[R7,#120] (R0) to [R7,#124] (R1) without touching
  // either the guard or the frame layout.
  ASSERT_EQ(Bytes.substr(Text + 0x156, 2), StringRef("\xbb\x6f", 2));
  for (bool ReadsSecond : {false, true}) {
    SCOPED_TRACE(ReadsSecond);
    auto Patched = Bytes.str();
    if (ReadsSecond)
      Patched[Text + 0x156] ^= 0x40;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-thumb-home", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Patched;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      auto Source = decompileToSource(Path.str().str(), 120, {}, LLVM, "c");
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const auto Call =
          StringRef(*Source).split("sub_401134(9, ").second.split('\n').first;
      ASSERT_FALSE(Call.empty());
      EXPECT_EQ(Call.contains("__builtin_trap()"), ReadsSecond) << Call.str();
      EXPECT_EQ(Call.starts_with("0)"), !ReadsSecond) << Call.str();
    }
  }
}

TEST(WindowsEHModesCorpus, ThumbCookieAccountsForTheSlotInItsCaller) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/arm/native/gs/o0/abi-probe/"
                     "seh_probe-msvc-arm-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Bytes = (*File)->getBuffer();
  constexpr size_t Text = 0x400;
  ASSERT_EQ(Bytes.substr(Text + 0x13e, 4), StringRef("\xff\xf7\x5f\xff", 4));
  ASSERT_EQ(Bytes.substr(Text + 0x1074, 4), StringRef("\x02\x20\xfb\xde", 4));
  ASSERT_EQ(Bytes.substr(Text + 0x1a60, 4), StringRef("\xe5\xff\xff\xff", 4));

  // Vary the save, the second MOV32T, the pop's branch, the wrapper, the
  // verifier's literal, the reporting call, the caller's adjustment,
  // the fast-fail reason or the bit that selects the aligned form.
  for (size_t Offset : {0u, 0x14u, 0x1au, 0x2cu, 0x3cu, 0x5cu, 0x7eu, 0x1c4u,
                        0x1074u, 0x1a60u}) {
    SCOPED_TRACE(Offset);
    auto Patched = Bytes.str();
    if (Offset)
      Patched[Text + Offset] ^= 1;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-arm-gs", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Patched;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      auto Source =
          decompileToSource(Path.str().str(), 120, {"--func=0x401134"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const auto Body = StringRef(*Source).rsplit(" sub_401134(").second;
      ASSERT_FALSE(Body.empty());
      EXPECT_EQ(Body.contains("sub_401000("), Offset != 0);
      EXPECT_EQ(Body.contains("sub_401018("), Offset != 0);
      EXPECT_EQ(Body.count(LLVM ? "__atomic_store("
                                : "neverd_mem_store_relaxed_i32("),
                Offset ? 0u : 1u);
      EXPECT_EQ(
          Body.count(LLVM ? "__atomic_load(" : "neverd_mem_load_relaxed_i32("),
          Offset ? 0u : 1u);
      if (!Offset) {
        EXPECT_EQ(Body.count("sub_401034("), 1u);
        EXPECT_FALSE(Body.contains("no recovered"));
        EXPECT_TRUE(Body.contains("__finally"));
        EXPECT_TRUE(Body.contains("__except"));
        for (const char *Func : {"--func=0x401034", "--func=0x401588"}) {
          auto Check = decompileToSource(Path.str().str(), 120, {Func}, LLVM);
          ASSERT_TRUE(static_cast<bool>(Check)) << toString(Check.takeError());
          EXPECT_FALSE(StringRef(*Check).contains("sub_40104C("));
          EXPECT_TRUE(StringRef(*Check).contains("sub_401060("));
        }
      }
      if (!Offset || Offset == 0x1074) {
        auto Failure =
            decompileToSource(Path.str().str(), 120, {"--func=0x40206C"}, LLVM);
        ASSERT_TRUE(static_cast<bool>(Failure))
            << toString(Failure.takeError());
        EXPECT_EQ(StringRef(*Failure).contains("movs r0, #2\\n\\tudf #0xFB"),
                  !Offset);
      }
    }
  }
}

TEST(WindowsEHModesCorpus, ThumbGuardWithoutArgumentHomesRestoresItsRegisters) {
  for (bool Wide : {false, true}) {
    const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                       "corpus/windows-eh/msvc" / (Wide ? "" : "vs2019") /
                       "arm/native/gs/o2/windows-seh-tests/"
                       "xcpt4-msvc-arm-native-gs-o2.exe";
    SCOPED_TRACE(Input.string());
    auto Reader = Loader::create(Input);
    ASSERT_TRUE(Reader);
    auto Image = Reader->load(Input);
    ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    auto Low = Builder.build(*Image, Dec, 0x401308);
    ASSERT_TRUE(Low.ExceptionMetadata && Low.ExceptionMetadata->GSCookie);
    const auto Sites = [&] {
      return seh_local_unwind::arm32CookieSites(*Image, Low);
    };
    auto Pair = Sites();
    ASSERT_TRUE(Pair);
    EXPECT_EQ(Pair->Save, Wide ? 0x40130cu : 0x40130au);
    EXPECT_EQ(Pair->Check, Wide ? 0x4029ecu : 0x4029bau);
    EXPECT_EQ(Pair->Offset, Wide ? -28 : -24);
    // An equal stack delta does not certify which registers unwind restores.
    auto &Codes = Low.ExceptionMetadata->UnwindOperations;
    ASSERT_GE(Codes.size(), 5u);
    ASSERT_EQ(Codes[3].RegisterMask, Wide ? 0x41f0u : 0x40f0u);
    Codes[3].RegisterMask ^= 0x18;
    EXPECT_FALSE(Sites());
    Codes[3].RegisterMask ^= 0x18;
    Codes[0].RegisterMask ^= 0xc0; // R6 in place of R7
    EXPECT_FALSE(Sites());
    Codes[0].RegisterMask ^= 0xc0;
    Codes[1].StackOffset += 4;
    Codes[2].StackOffset -= 4;
    EXPECT_FALSE(Sites());
    Codes[2].StackOffset += 4;
    Codes[1].StackOffset -= 4;
    EXPECT_TRUE(Sites());
    // Exchange R4 for R3 without changing the number of words. Also try
    // changing only the local deallocation immediately before the BL.
    const va_t Mask = Wide ? 2 : 0;
    for (va_t At :
         {Low.Entry + Mask, Pair->Check + 4 + Mask, Pair->Check - 2}) {
      const auto *Byte = Image->readVA(At, 1);
      ASSERT_TRUE(Byte);
      const uint8_t Original = *Byte;
      const uint8_t Changed = Original ^ (At == Pair->Check - 2 ? 1 : 0x18);
      ASSERT_TRUE(Image->writeVA(At, &Changed, 1));
      EXPECT_FALSE(Sites()) << At;
      ASSERT_TRUE(Image->writeVA(At, &Original, 1));
    }
    ASSERT_TRUE(Sites());
    auto &GS = *Low.ExceptionMetadata->GSCookie;
    GS.CookieOffset -= 4;
    GS.Payload.front() = GS.CookieOffset | 1;
    EXPECT_FALSE(Sites());
  }
}

TEST(WindowsEHModesCorpus, Arm64GuardedDestructorsUseTheParentsLocalBase) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/aarch64/native/gs/o2/"
                     "windows-seh-tests/xcpt4-msvc-aarch64-native-gs-o2.exe";
  auto Reader = Loader::create(Input);
  ASSERT_NE(Reader, nullptr);
  auto Image = Reader->load(Input);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  CFGBuilder Builder;
  Builder.setAnalysisRecoveryEnabled(true);
  auto Low = Builder.build(*Image, Dec, 0x140004450);
  ASSERT_TRUE(Low.ExceptionMetadata);
  const auto &EH = *Low.ExceptionMetadata;
  ASSERT_TRUE(EH.Cxx && EH.GSCookie);
  const auto Local = seh_local_unwind::arm64CxxGuardFrame(*Image, Low);
  // Incoming SP - (saved registers + push_cookie + local allocation).
  ASSERT_EQ(Local, 32u + 16u + 208u);
  const auto Refused = [&](const ExceptionFunction &Function, uint32_t Bytes) {
    return !coff_loader::msvcCxxBridgeRefusal(Image->Arch, Function, &*Image,
                                              Bytes)
                .empty();
  };
  EXPECT_TRUE(Refused(EH, 0));
  EXPECT_TRUE(Refused(EH, 48));
  EXPECT_FALSE(Refused(EH, *Local));
  ExceptionFunction Other = EH;
  Other.GSCookie->CookieOffset -= 8;
  Other.GSCookie->Payload[0] = Other.GSCookie->CookieOffset | 2;
  EXPECT_TRUE(Refused(Other, *Local));
  Other = EH;
  Other.GSCookie->HasUnwindHandler = false;
  Other.GSCookie->Payload[0] &= ~2u;
  EXPECT_TRUE(Refused(Other, *Local));
  Other = EH;
  Other.GSCookie->Payload[0] |= 1;
  EXPECT_TRUE(Refused(Other, *Local));
  Other = EH;
  Other.Cxx->IsNoExcept = true;
  EXPECT_TRUE(Refused(Other, *Local));
  Image->BytePatchRanges.emplace_back(0x140004464, 4);
  EXPECT_FALSE(seh_local_unwind::arm64CxxGuardFrame(*Image, Low));
  EXPECT_TRUE(Refused(EH, *Local));
  Image->BytePatchRanges.clear();
  bool Changed = false;
  for (auto &B : Low.Blocks)
    for (auto &O : B.Ops)
      if (O.Addr == 0x140004464 && O.Output == NdVar::reg(a64reg::X19, 8)) {
        O.Output = NdVar::reg(a64reg::X20, 8);
        Changed = true;
      }
  ASSERT_TRUE(Changed);
  EXPECT_FALSE(seh_local_unwind::arm64CxxGuardFrame(*Image, Low));

  // The source view chooses C++ for this image. The C ABI bridge belongs
  // to the explicit C view, which can be compiled without native C++ EH.
  auto Cxx = decompileToSource(Input, 240);
  ASSERT_TRUE(static_cast<bool>(Cxx)) << toString(Cxx.takeError());
  const auto Guarded =
      StringRef(*Cxx).split(" sub_140004450(void) {").second.split("\n}").first;
  EXPECT_EQ(Guarded.count("catch (...)"), 2u);
  EXPECT_TRUE(Guarded.contains("unwind cleanup(state=0)"));
  EXPECT_TRUE(Guarded.contains("unwind cleanup(state=1)"));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source = decompileToSource(Input, 240, {}, LLVM, "c");
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef C(*Source);
    EXPECT_FALSE(C.contains("requires an ARM64 funclet bridge"));
    EXPECT_TRUE(C.contains("neverd_eh_msvc_invoke_gs(sub_"));
    EXPECT_TRUE(C.contains("neverd_eh_msvc_setjmp("));
    EXPECT_TRUE(C.contains("sub_140006D38"));
    EXPECT_TRUE(C.contains("sub_140006D4C"));
    EXPECT_TRUE(C.contains("gs.cookie_offset=-40, ehandler=0, uhandler=1"));
  }
}

TEST(WindowsEHModesCorpus, Arm64GuardedCatchRequiresADecodedReturn) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/aarch64/native/gs/o2/"
                     "abi-probe/cxx_eh_probe-msvc-aarch64-native-gs-o2.exe";
  auto Reader = Loader::create(Input);
  ASSERT_NE(Reader, nullptr);
  auto Image = Reader->load(Input);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  // Stop at the throw, just as the full module's no-return proof does.
  constexpr va_t Parent = 0x140001188, Catch = 0x140002038;
  constexpr va_t Target = 0x140001200;
  constexpr uint32_t Extent = 32 + 16 + 96;
  Image->UserNoReturn[0x140001EDC] = true;
  Decoder Dec;
  ASSERT_TRUE(Dec.init(*Image));
  CFGBuilder Builder;
  Builder.setAnalysisRecoveryEnabled(true);
  const auto First = Builder.build(*Image, Dec, Parent);
  const auto Candidate = seh_local_unwind::arm64GuardedResume(*Image, First);
  ASSERT_TRUE(Candidate);
  EXPECT_EQ(Candidate->Target, Target);
  EXPECT_EQ(Candidate->LocalBytes, Extent);
  EXPECT_FALSE(seh_local_unwind::arm64CxxGuardFrame(*Image, First));
  EXPECT_FALSE(seh_local_unwind::projectArm64StackCookie(*Image, First));

  const std::set<va_t> Roots{Target};
  Builder.setCrossFunctionContinuationRoots(&Roots);
  auto F = Builder.build(*Image, Dec, Parent);
  const auto Local = [&] {
    return seh_local_unwind::arm64CxxGuardFrame(*Image, F);
  };
  EXPECT_FALSE(Local());
  F.CxxContinuationEntries.push_back({Target, Catch, 0x140002064, 0});
  ASSERT_EQ(Local(), Extent);
  const auto Source = seh_local_unwind::projectArm64StackCookie(*Image, F);
  ASSERT_TRUE(Source);
  bool Seen = false;
  for (const auto &Block : Source->Blocks) {
    if (Block.StartAddr != Target)
      continue;
    Seen = true;
    EXPECT_TRUE(Block.ExceptionalSuccs.empty());
    ASSERT_GE(Block.Ops.size(), 3u);
    const auto Seed = [&](size_t Index, uint64_t Reg, uint64_t Distance) {
      const auto &Op = Block.Ops[Index];
      EXPECT_EQ(Op.Opcode, NdOp::INT_SUB);
      EXPECT_EQ(Op.Output, NdVar::reg(Reg, 8));
      ASSERT_EQ(Op.NumInputs, 2u);
      EXPECT_EQ(Op.Inputs[0], NdVar::reg(a64reg::SP, 8));
      EXPECT_EQ(Op.Inputs[1], NdVar::scalar(Distance, 8));
    };
    Seed(0, a64reg::X29, 32);
    Seed(1, a64reg::X19, Extent);
    Seed(2, a64reg::SP, Extent);
  }
  ASSERT_TRUE(Seen);
  auto Tail = llvm::find_if(
      F.Blocks, [&](const LowBlock &B) { return B.StartAddr == Target; });
  ASSERT_NE(Tail, F.Blocks.end());
  ASSERT_FALSE(Tail->ExceptionalSuccs.empty());
  auto &Edge = Tail->ExceptionalSuccs.front();
  ASSERT_EQ(Edge.SourceVA, Target + 8);
  Edge.SourceVA -= 4;
  EXPECT_FALSE(Local());
  Edge.SourceVA += 4;
  Edge.BlockId = 0;
  EXPECT_FALSE(Local());
  Edge.BlockId = -1;
  ASSERT_EQ(Local(), Extent);
  auto &Entry = F.CxxContinuationEntries.front();
  Entry.SourceEntry += 4;
  EXPECT_FALSE(Local());
  Entry.SourceEntry = Catch;
  Entry.ReturnAddr = Parent;
  EXPECT_FALSE(Local());
  Entry.ReturnAddr = 0x140002060; // LDP, not the handler's RET.
  EXPECT_FALSE(Local());
  Entry.ReturnAddr = 0x140002064;
  Entry.ReturnSeq = -1;
  EXPECT_FALSE(Local());
  Entry.ReturnSeq = 0;
  Entry.Target += 4;
  EXPECT_FALSE(Local());
  Entry.Target = Target;
  ASSERT_TRUE(F.ExceptionMetadata && F.ExceptionMetadata->Cxx);
  auto &EH = *F.ExceptionMetadata;
  ASSERT_TRUE(EH.GSCookie);
  const auto Allowed = [&](const ExceptionFunction &Record) {
    return coff_loader::msvcCxxBridgeRefusal(Image->Arch, Record, &*Image,
                                             Extent)
        .empty();
  };
  ASSERT_TRUE(Allowed(EH));
  auto Other = EH;
  Other.GSCookie->HasExceptionHandler = false;
  Other.GSCookie->Payload[0] &= ~1u;
  EXPECT_FALSE(Allowed(Other));
  Other = EH;
  Other.Cxx->UnwindMap[1].ToState = -1;
  EXPECT_FALSE(Allowed(Other));
  EH.Cxx->TryBlocks.front().Handlers.front().CatchObjectOffset = -int(Extent);
  EXPECT_FALSE(seh_local_unwind::arm64GuardedResume(*Image, F));
  EXPECT_FALSE(Local());
}

TEST(WindowsEHModesCorpus, Arm64GuardedCatchReturnsTheCheckedResult) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/aarch64/native/gs/o2/"
                     "abi-probe/cxx_eh_probe-msvc-aarch64-native-gs-o2.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Bytes = (*File)->getBuffer();
  constexpr size_t Text = 0x400;
  ASSERT_EQ(Bytes.substr(Text + 0x200, 4), StringRef("\x60\x02\x40\xb9", 4));
  ASSERT_EQ(Bytes.substr(Text + 0x105c, 4), StringRef("\0\0\x08\x91", 4));
  // Change the result register, read beyond the local allocation, undo a
  // different allocation or have the catch skip the result instruction.
  struct Change {
    size_t Offset;
    unsigned Mask;
  };
  for (const auto [Offset, Mask] :
       {Change{0, 0}, Change{0x200, 1}, Change{0x201, 0x60},
        Change{0x205, 0x40}, Change{0x105d, 0x10}}) {
    SCOPED_TRACE(Offset);
    auto Patched = Bytes.str();
    Patched[Text + Offset] ^= Mask;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-gs", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Patched;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      auto Source = decompileToSource(Path.str().str(), 120,
                                      {"--func=0x140001188"}, LLVM, "c");
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const StringRef C(*Source);
      EXPECT_EQ(C.contains("neverd.analysis-only"), Offset != 0);
      EXPECT_EQ(C.contains("neverd_eh_msvc_invoke_gs(sub_140001188_eh_call_"),
                !Offset);
      if (!Offset) {
        EXPECT_TRUE(C.contains("return 0x140001200;"));
        EXPECT_TRUE(C.contains("gs.cookie_offset=-40, ehandler=1, uhandler=1"));
      }
    }
  }
}

TEST(WindowsEHModesCorpus, Arm64StackCookieRequiresTheWholePair) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/aarch64/native/gs/o0/"
                     "abi-probe/seh_probe-msvc-aarch64-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Bytes = (*File)->getBuffer();
  constexpr size_t Text = 0x400;
  ASSERT_EQ(Bytes.substr(Text + 0x1a4, 4), StringRef("\x97\xff\xff\x97", 4));
  ASSERT_EQ(Bytes.substr(Text + 0x29c, 4), StringRef("\x61\xff\xff\x97", 4));

  // Change a single operand of the store, global load, conditional branch,
  // failure thunk, second comparison, terminal trap or epilogue. Neither
  // end of a mismatched pair may consume the other end's stack adjustment.
  for (size_t Offset :
       {0u, 0x10u, 0x28u, 0x34u, 0x58u, 0x80u, 0xacu, 0xb0u, 0x298u, 0x1578u}) {
    SCOPED_TRACE(Offset);
    auto Patched = Bytes.str();
    if (Offset)
      Patched[Text + Offset] ^= Offset == 0x1578 ? 0x20 : 1;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-gs", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Patched;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    // Check the generated frame offsets before compact stack rendering.
    for (bool LLVM : {false, true}) {
      auto Source = decompileToSource(Path.str().str(), 120,
                                      {"--func=0x140001198", "--exact"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      if (!Offset || Offset == 0x1578) {
        auto Failure = decompileToSource(Path.str().str(), 120,
                                         {"--func=0x140002570"}, LLVM);
        ASSERT_TRUE(static_cast<bool>(Failure))
            << toString(Failure.takeError());
        EXPECT_EQ(StringRef(*Failure).contains("mov w0, #2\\n\\tbrk #0xF003"),
                  !Offset);
      }
      const auto Body = StringRef(*Source).rsplit(" sub_140001198(").second;
      ASSERT_FALSE(Body.empty());
      EXPECT_EQ(Body.count(LLVM ? "__atomic_store("
                                : "neverd_mem_store_relaxed_i64("),
                Offset ? 0u : 1u);
      EXPECT_EQ(
          Body.count(LLVM ? "__atomic_load(" : "neverd_mem_load_relaxed_i64("),
          Offset ? 0u : 1u);
      if (!Offset) {
        EXPECT_EQ(Body.count("sub_140001070("), 1u);
        EXPECT_TRUE(
            Body.contains(LLVM ? "&frame0 + 88" : "&stack_storage.var_m28"));
        EXPECT_FALSE(Body.contains("no recovered"));
      } else {
        EXPECT_TRUE(Body.contains("sub_140001000("));
        EXPECT_TRUE(Body.contains("sub_140001020("));
      }
    }
  }
}

TEST(WindowsEHModesCorpus, Arm64UnownedLeafKeepsItsRegisterAndUnwind) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2026/aarch64/native/gs/o2/"
                     "windows-seh-tests/xcpt4-msvc-aarch64-native-gs-o2.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Pattern("\xfd\x7b\xbf\xa9\x28\x03\x40\xb9\x08\x09\x00\x11"
                          "\x28\x03\x00\xb9\xfd\x7b\xc1\xa8\xc0\x03\x5f\xd6"
                          "\x61\x00\x00\xd4",
                          28);
  // Eight scope-owned siblings have the same bytes. Select just the
  // separate entry at RVA 0x59fc in the fixture's .text section.
  constexpr size_t Pos = 0x400 + (0x59fc - 0x1000);
  ASSERT_EQ((*File)->getBuffer().substr(Pos, Pattern.size()), Pattern);
  for (unsigned Offset : {0u, 9u, 12u, 24u}) {
    SCOPED_TRACE(Offset);
    std::string Bytes = (*File)->getBuffer().str();
    if (Offset)
      Bytes[Pos + Offset] ^= Offset == 12 ? 0x40 : 0x04;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-leaf", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      auto Source = decompileToSource(Path.str().str(), 120,
                                      {"--func=0x1400059FC"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      StringRef Text(*Source);
      EXPECT_EQ(Text.contains(".seh_proc sub_1400059FC"), Offset == 0);
      if (!Offset) {
        EXPECT_EQ(Text.count(".seh_save_fplr_x 16"), 2u);
        EXPECT_TRUE(Text.contains("ldr w8, [x25]"));
        EXPECT_TRUE(Text.contains("str w8, [x25]"));
        EXPECT_FALSE(Text.contains("__builtin_trap"));
      }
    }
  }
}

TEST(WindowsEHModesCorpus, Win32StandalonePrintKeepsOnlyStackWords) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o2/"
                     "windows-seh-tests/xcpt4-msvc-x86-native-gs-o2.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Pattern("\x8D\x44\x24\x08\x50\x6A\0\xFF\x74\x24\x0C"
                          "\x6A\x01\xFF\x15",
                          15);
  const auto Pos = (*File)->getBuffer().find(Pattern);
  ASSERT_NE(Pos, StringRef::npos);
  ASSERT_EQ(Pos, (*File)->getBuffer().rfind(Pattern));
  for (unsigned Offset : {0u, 3u, 12u, 15u, 24u}) {
    SCOPED_TRACE(Offset);
    std::string Bytes = (*File)->getBuffer().str();
    if (Offset)
      Bytes[Pos + Offset] ^= 4;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-print", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    auto Source =
        decompileToSource(Path.str().str(), 120, {"--func=0x401530"}, false);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    StringRef Text(*Source);
    EXPECT_EQ(Text.contains("no recovered semantics at 0x401645"), Offset != 0);
    if (!Offset) {
      EXPECT_TRUE(Text.contains("sub_403DA0(\"failed, count = %d\\n\","));
      EXPECT_TRUE(Text.contains("__asm { fwait }"));
    }
  }
}

// The runtime passes a handler its parent's frame pointer, which names the
// saved register area. The nine termination handlers instead update the word
// at the bottom of that frame, which the parent keeps in X25, 400 bytes below.
TEST(WindowsEHModesCorpus, Arm64LocalUnwindUsesProvenParentWord) {
  auto Expectations = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(Expectations))
      << toString(Expectations.takeError());
  auto Artifact = selectUnique(
      *Expectations, {"xcpt4", "msvc", "aarch64", "native", true, "o2", 2026});
  ASSERT_TRUE(static_cast<bool>(Artifact)) << toString(Artifact.takeError());
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / (*Artifact)->Path;
  for (bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC);
    // The assertion below checks the byte offset from the original frame.
    auto Source = decompileToSource(Input, 240, {"--exact"}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    auto Parent =
        decompileToSource(Input, 240, {"--func=0x140001650", "--exact"}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Parent)) << toString(Parent.takeError());
    for (StringRef Address :
         {"1400058C4", "14000592C", "140005948", "140005964", "1400059E0",
          "140005A48", "140005A64", "140005A80", "140005AFC"}) {
      SCOPED_TRACE(Address.str());
      const std::string Name = "sub_" + Address.str() + "(";
      const std::string Site =
          LLVMC ? Name + "1, (uint64_t)(uintptr_t)(((char*)&frame0 + 400)));"
                : "/* finally handler @ 0x" + Address.str() + " */";
      EXPECT_TRUE(StringRef(*Source).contains(Site));
      EXPECT_TRUE(StringRef(*Parent).contains(Site));
      const auto At = Source->rfind(Name);
      ASSERT_NE(At, std::string::npos);
      const StringRef Body = StringRef(*Source).substr(At).split("\n}").first;
      EXPECT_TRUE(Body.contains("(arg1 - 400)"));
      EXPECT_FALSE(Body.contains("__builtin_trap"));
    }
    // These filters use the same word as the termination handlers.
    // Losing any one of them drops the parent's LLVM C scopes.
    if (LLVMC)
      EXPECT_FALSE(StringRef(*Parent).contains(
          "neverd.seh: not lowered: no __try here"));
    for (StringRef Text : {StringRef(*Source), StringRef(*Parent)}) {
      if (LLVMC) {
        for (StringRef Entry : {"140005C0C", "140005C70", "140005C84"}) {
          const auto At = Text.find("__except (sub_" + Entry.str() + "(");
          ASSERT_NE(At, StringRef::npos);
          const auto Clause = Text.substr(At).split('\n').first;
          EXPECT_TRUE(Clause.contains("GetExceptionInformation()"));
          EXPECT_TRUE(Clause.contains("(void *)((char *)&frame0 + 400)"));
        }
        // Which the word that the handlers update lies 400 bytes below.
        EXPECT_TRUE(Text.contains("struct {\n        uint32_t var_m1E0;"));
      } else {
        EXPECT_TRUE(Text.contains("__except (stack_storage.var_m1E0 - 3)"));
      }
    }
    // Without the parent, its register is the handler's parameter.
    auto Filter = decompileToSource(Input, 120, {"--func=0x140005C84"}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Filter)) << toString(Filter.takeError());
    EXPECT_TRUE(StringRef(*Filter).contains("parent_X25"));
    EXPECT_FALSE(StringRef(*Filter).contains("__builtin_trap"));
    auto Leaf = decompileToSource(Input, 120, {"--func=0x1400058C4"}, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Leaf)) << toString(Leaf.takeError());
    EXPECT_TRUE(StringRef(*Leaf).contains("parent_X25"));
    EXPECT_FALSE(StringRef(*Leaf).contains("__builtin_trap"));
  }

  // A direct call of the same handler is no longer a local unwind.
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  auto Bytes = (*File)->getBuffer().str();
  const StringRef Unwind("\x20\x07\x40\xf9\xcf\x0a\x00\x94", 8);
  const auto At = StringRef(Bytes).find(Unwind);
  ASSERT_NE(At, StringRef::npos);
  ASSERT_EQ(StringRef(Bytes).rfind(Unwind), At);
  // BL at 0x1400024E0 now targets 0x1400058C4.
  Bytes[At + 4] = static_cast<char>(0xf9);
  Bytes[At + 5] = static_cast<char>(0x0c);
  SmallString<128> Path;
  int FD;
  ASSERT_FALSE(
      sys::fs::createTemporaryFile("neverd-direct-cleanup", "exe", FD, Path));
  FileRemover Remove(Path);
  raw_fd_ostream OS(FD, true);
  OS << Bytes;
  OS.close();
  ASSERT_FALSE(OS.has_error());
  auto Direct =
      decompileToSource(Path.str().str(), 240, {"--func=0x140001650"}, true);
  ASSERT_TRUE(static_cast<bool>(Direct)) << toString(Direct.takeError());
  EXPECT_TRUE(StringRef(*Direct).contains("sub_1400058C4();"));
}

// These two outlined bodies are outside the parent's active scope rows.
// Their local unwind arguments still name different blocks of that parent.
TEST(WindowsEHModesCorpus, Arm64OutlinedUnwindsKeepTheirParentTargets) {
  auto Expectations = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(Expectations))
      << toString(Expectations.takeError());
  auto Artifact = selectUnique(
      *Expectations, {"xcpt4", "msvc", "aarch64", "native", false, "o2"});
  ASSERT_TRUE(static_cast<bool>(Artifact)) << toString(Artifact.takeError());
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / (*Artifact)->Path;
  for (bool Raw : {false, true}) {
    SmallVector<StringRef> Options;
    if (Raw)
      Options.push_back("--no-opt");
    auto Source = decompileToSource(Input, 240, Options, true);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    EXPECT_FALSE(StringRef(*Source).contains("neverd.not-decompiled"));
    for (StringRef Name : {"sub_1400058B0", "sub_1400058E4"}) {
      const size_t At = Source->rfind(Name.str() + "(");
      ASSERT_NE(At, std::string::npos);
      StringRef Body = StringRef(*Source).substr(At).split("\n}").first;
      const size_t Call = Body.find("_local_unwind(");
      ASSERT_NE(Call, StringRef::npos);
      StringRef Argument = Body.substr(Call).split(';').first;
      EXPECT_TRUE(Argument.contains(Name == "sub_1400058B0"
                                        ? "(sub_140001560) + 0x1284ULL"
                                        : "(sub_140001560) + 0x12D4ULL"))
          << Argument.str();
    }
  }
}

TEST(WindowsEHModesCorpus, WindowsStartupPreservesExitRegister) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc";
  for (bool Wide : {false, true}) {
    SCOPED_TRACE(Wide);
    const auto Input =
        Root / (Wide ? "vs2019/x86_64/fh4/no-gs/o2/windows-seh-tests/"
                       "xframe_eh_exe-msvc-x86_64-fh4-no-gs-o2.exe"
                     : "x86/native/gs/o2/windows-seh-tests/"
                       "nested_collided-msvc-x86-native-gs-o2.exe");
    const std::array<StringRef, 1> Select{Wide ? "--func=0x140001890"
                                               : "--func=0x401534"};
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      auto Source = decompileToSource(Input, 120, Select, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const auto Code = StringRef(*Source);
      EXPECT_TRUE(Code.contains(Wide ? "movq %rbx, %rcx" : "movl %esi, %ecx"));
      EXPECT_TRUE(Code.contains("jmp neverd_startup_"));
      const auto Body =
          Code.split("static __attribute__((used, noinline))").second;
      EXPECT_GE(Body.count("__try {"), Wide ? 3U : 1U);
      if (!Wide) {
        EXPECT_TRUE(Body.contains("sub_401A31()"));
        EXPECT_EQ(Body.count("sub_401805("), 2U);
        EXPECT_FALSE(Body.contains("sub_401805()"));
        EXPECT_GE(Body.count(" exit("), 2U);
      }
      EXPECT_TRUE(Code.contains("__except ("));
      EXPECT_TRUE(Code.contains("exit("));
      EXPECT_FALSE(Code.contains("no recovered"));
      EXPECT_FALSE(Code.contains("incoming register has no definition"));
    }
  }
}

TEST(WindowsEHModesCorpus, StartupUsesLiftedHandlerAndOmittedMain) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/vs2019";
  const auto Wide = Root / "x86_64/fh3/gs/o0/abi-probe/"
                           "seh_probe-msvc-x86_64-fh3-gs-o0.exe";
  auto Source = decompileToSource(Wide, 120, {}, true);
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  const auto Body =
      StringRef(*Source)
          .split("neverd_startup_sub_140001468(uint64_t neverd_startup_reg) {")
          .second.split("\n}")
          .first;
  EXPECT_GE(Body.count("__except ("), 3U);
  EXPECT_FALSE(Body.contains("no recovered"));
  const auto Narrow = Root / "x86/native/gs/o0/abi-probe/"
                             "cxx_eh_probe-msvc-x86-native-gs-o0.exe";
  const std::array<StringRef, 1> Select{"--func=0x4016e8"};
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Single = decompileToSource(Narrow, 120, Select, LLVM);
    ASSERT_TRUE(static_cast<bool>(Single)) << toString(Single.takeError());
    const auto Args =
        StringRef(*Single).split(" = sub_4014D0(").second.split(");").first;
    EXPECT_EQ(Args.count(','), 2U);
    EXPECT_FALSE(StringRef(*Single).contains("no recovered"));
  }
}

TEST(WindowsEHModesCorpus, OmittedMainNeedsTheFullArgumentSequence) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2019/x86/native/gs/o0/abi-probe/"
                     "cxx_eh_probe-msvc-x86-native-gs-o0.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const auto Bytes = (*File)->getBuffer();
  const StringRef Setup("\x57\x56\xff\x30\xe8\xee\xfc\xff\xff\x83\xc4\x0c", 12);
  ASSERT_EQ(Bytes.count(Setup), 1U);
  const std::array<StringRef, 1> Select{"--func=0x4016e8"};
  // Change just envp, argv, argc or the caller's stack adjustment.
  for (const auto &[Offset, Byte] :
       {std::pair{0, 0x52}, {1, 0x57}, {3, 0x36}, {11, 0x08}}) {
    SCOPED_TRACE(Offset);
    auto Patched = Bytes.str();
    Patched[Bytes.find(Setup) + Offset] = static_cast<char>(Byte);
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-main", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Patched;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      auto Source = decompileToSource(Path.str().str(), 120, Select, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      EXPECT_TRUE(StringRef(*Source).contains(" = sub_4014D0();"));
    }
  }
}

TEST(WindowsEHModesCorpus, StartupDeclinesDifferentExitRegister) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/x86/native/gs/o2/windows-seh-tests/"
      "nested_collided-msvc-x86-native-gs-o2.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  auto Bytes = (*File)->getBuffer().str();
  const StringRef Tail("\x6a\x07\xe8\x8d\x03\x00\x00\x56\xe8", 9);
  ASSERT_EQ(StringRef(Bytes).count(Tail), 1U);
  Bytes[StringRef(Bytes).find(Tail) + 7] = 0x57; // push edi instead of esi
  SmallString<128> Path;
  int FD;
  ASSERT_FALSE(sys::fs::createTemporaryFile("neverd-startup", "exe", FD, Path));
  FileRemover Remove(Path);
  raw_fd_ostream OS(FD, true);
  OS << Bytes;
  OS.close();
  ASSERT_FALSE(OS.has_error());
  const std::array<StringRef, 1> Select{"--func=0x401534"};
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source = decompileToSource(Path.str().str(), 120, Select, LLVM);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    EXPECT_FALSE(StringRef(*Source).contains("jmp neverd_startup_"));
  }
}

TEST(WindowsEHModesCorpus, Win32OnexitInitializationSkipsResumedInputs) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/clang-cl/x86/native/gs/o0/abi-probe/"
                     "cxx_eh_probe-clang-cl-x86-native-gs-o0.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Full = decompileToSource(Input, 120, {}, LLVM);
    ASSERT_TRUE(static_cast<bool>(Full)) << toString(Full.takeError());
    const auto Call =
        StringRef(*Full).split("sub_401FC1((void*)").second.split('\n').first;
    EXPECT_TRUE(Call.contains("1, 0, 0)")) << Call.str();
    for (bool Alone : {false, true}) {
      SCOPED_TRACE(Alone);
      const std::array<StringRef, 1> Select{"--func=0x401fc1"};
      auto Single = Alone ? decompileToSource(Input, 120, Select, LLVM)
                          : Expected<std::string>(*Full);
      ASSERT_TRUE(static_cast<bool>(Single)) << toString(Single.takeError());
      const auto Body = StringRef(*Single)
                            .rsplit("sub_401FC1(void* arg0,")
                            .second.split(" {\n")
                            .second.split("\n}")
                            .first;
      ASSERT_FALSE(Body.contains("__builtin_trap()"));
      ASSERT_TRUE(Body.contains("pushl %esi"));
      const auto Resume = Body.split("int3").second;
      EXPECT_TRUE(Resume.contains("pushl 8(%ebp)"));
      EXPECT_TRUE(Resume.contains("calll *___guard_check_icall_fptr"));
      EXPECT_TRUE(Resume.contains("calll *20(%ebp)"));
      EXPECT_TRUE(Resume.contains("calll __seh_filter_dll"));
    }
  }

  // A different saved input or filter import invalidates the resumed
  // path even if both successful paths and the breakpoint still match.
  for (StringRef Needle :
       {StringRef("\x50\xff\x75\x08\xff\x15"), StringRef("_seh_filter_dll")}) {
    const bool ChangedImport = Needle == "_seh_filter_dll";
    SCOPED_TRACE(ChangedImport ? "filter import" : "saved slot");
    auto File = MemoryBuffer::getFile(Input.string());
    ASSERT_TRUE(File);
    auto Bytes = (*File)->getBuffer().str();
    const auto At = StringRef(Bytes).find(Needle);
    ASSERT_NE(At, StringRef::npos);
    Bytes[At + 3] ^= 4;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-onexit-resume", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    for (bool LLVM : {false, true}) {
      auto Source =
          decompileToSource(Path.str().str(), 120, {"--func=0x401fc1"}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      EXPECT_FALSE(
          StringRef(*Source).contains("calll *___guard_check_icall_fptr"));
      EXPECT_TRUE(StringRef(*Source).contains("__debugbreak()"));
      // Reading the caller EBP instead of the incoming ESI no longer
      // needs the missing register. Only the import mutation still does.
      EXPECT_EQ(StringRef(*Source).contains("__builtin_trap()"), ChangedImport);
    }
  }

  // The last variant embeds the entire E8 rel32 pattern in a MOV.
  // There is no __p__commode call to prove the destination of the store.
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  const StringRef Embedded("\x8b\xf0\xe8\x8a\x10\x00\x00\x6a\x01\x89\x30\xe8",
                           12);
  for (StringRef Needle : {StringRef("\x83\xfe\x01\x75\x62"),
                           StringRef("_initialize_onexit_table"),
                           StringRef("\x89\x0d\x80\x44\x40"), Embedded}) {
    auto Bytes = (*File)->getBuffer().str();
    const auto At = StringRef(Bytes).find(Needle);
    ASSERT_NE(At, StringRef::npos);
    if (Needle == Embedded)
      Bytes.replace(At, 2, "\xc7\x40");
    else
      Bytes[At + 2] ^= 1;
    SmallString<128> Path;
    int FD;
    ASSERT_FALSE(
        sys::fs::createTemporaryFile("neverd-onexit", "exe", FD, Path));
    FileRemover Remove(Path);
    raw_fd_ostream OS(FD, true);
    OS << Bytes;
    OS.close();
    ASSERT_FALSE(OS.has_error());
    auto Source = decompileToSource(Path.str().str(), 120, {}, true);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const auto Call =
        StringRef(*Source).split("sub_401FC1((void*)").second.split('\n').first;
    EXPECT_TRUE(Call.contains("no recovered")) << Call.str();
  }
}

// Every print of a count sets RCX and EDX alone. The local in the first stack
// slot, which follows R9's, is no argument of theirs whatever the format reads,
// and test43's is not even stored on the way that its handler resumes.  R8 and
// R9 pass zero unless the format converts them, as nothing sets them.
TEST(WindowsEHModesCorpus, Win64PrintDoesNotReuseTheBypassedLocal) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/vs2026/x86_64/fh3/gs/o2/"
                     "windows-seh-tests/xcpt4-msvc-x86_64-fh3-gs-o2.exe";
  auto File = MemoryBuffer::getFile(Input.string());
  ASSERT_TRUE(File);
  auto Patched = (*File)->getBuffer().str();
  constexpr size_t Format = 0x5870;
  ASSERT_EQ(StringRef(Patched).substr(Format, 19), "failed, count = %d\n");
  Patched.replace(Format, 15, "%d %d %d %d %d\n\0", 15);
  SmallString<128> Path;
  int FD;
  ASSERT_FALSE(
      sys::fs::createTemporaryFile("neverd-win64-print", "exe", FD, Path));
  FileRemover Remove(Path);
  raw_fd_ostream OS(FD, true);
  OS << Patched;
  OS.close();
  ASSERT_FALSE(OS.has_error());
  for (bool Extra : {false, true}) {
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(Extra);
      SCOPED_TRACE(LLVM);
      auto Source = decompileToSource(Extra ? Path.str().str() : Input.string(),
                                      240, {}, LLVM);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const auto Before = StringRef(*Source).split("    test44...").first;
      ASSERT_LT(Before.size(), Source->size());
      const auto Print =
          Before.rsplit(Extra ? "%d %d %d %d %d" : "failed, count = %d")
              .second.split('\n')
              .first;
      ASSERT_FALSE(Print.empty());
      EXPECT_EQ(Print.contains(", 0, 0);"), !Extra) << Print.str();
      EXPECT_EQ(Print.count("no recovered"), Extra ? 2u : 0u) << Print.str();
    }
  }
}

StringRef functionIn(StringRef Source, StringRef Address);

// A program's own print homes its argument registers for the runtime, which
// makes it a function of `...`: a call passes what the source names, and the
// routine that prints two plain texts takes nothing itself.  What a call
// leaves out is zero, except a word its literal format converts, for which no
// value is known.
TEST(WindowsEHModesCorpus, Win64LiteralPrintHomes) {
  const auto Root = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/clang-cl/x86_64/fh3/gs";
  for (bool Optimized : {false, true}) {
    const std::string Opt = Optimized ? "o2" : "o0";
    const auto Input =
        Root / Opt / "windows-seh-tests" /
        ("nested_collided-clang-cl-x86_64-fh3-gs-" + Opt + ".exe");
    SCOPED_TRACE(Input.string());
    const StringRef Print = Optimized ? "sub_1400012B0(" : "sub_1400014B0(";
    const StringRef Routine = Optimized ? "sub_140001190" : "sub_1400011E0";
    const std::string Called = (Routine + "()").str();
    // The operands of the routine's two prints.
    const auto Printed = [&](StringRef Source) {
      const auto [First, Second] = functionIn(Source, Routine.drop_front(4))
                                       .split(Print)
                                       .second.split(Print);
      return std::pair(First.split('\n').first.str(),
                       Second.split('\n').first.str());
    };
    for (bool LLVMC : {false, true}) {
      SCOPED_TRACE(LLVMC);
      auto Source = decompileToSource(Input, 120, {}, LLVMC);
      ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
      const auto [First, Second] = Printed(*Source);
      EXPECT_TRUE(StringRef(First).ends_with(", 0, 0, 0);")) << First;
      EXPECT_TRUE(StringRef(Second).ends_with(", 0, 0, 0);")) << Second;
      EXPECT_TRUE(StringRef(*Source).contains(Called));
      const std::array<StringRef, 1> Select{Optimized ? "--func=0x140001190"
                                                      : "--func=0x1400011e0"};
      auto Alone = decompileToSource(Input, 120, Select, LLVMC);
      ASSERT_TRUE(static_cast<bool>(Alone)) << toString(Alone.takeError());
      EXPECT_TRUE(StringRef(*Alone).contains(Print));
      EXPECT_FALSE(StringRef(*Alone).contains("no recovered"));
      if (!Optimized) {
        const std::array<StringRef, 1> Caller{"--func=0x140001bec"};
        auto Tail = decompileToSource(Input, 120, Caller, LLVMC);
        ASSERT_TRUE(static_cast<bool>(Tail)) << toString(Tail.takeError());
        EXPECT_TRUE(StringRef(*Tail).contains(Called));
        EXPECT_FALSE(StringRef(*Tail).contains("no recovered"));
      }
    }
    // Only decompile these copies: one format or the other converts a word,
    // the runtime's routine has another name, or the list starts a word later.
    const StringRef Home =
        Optimized ? "\x48\x8d\x7c\x24\x58" : "\x48\x8d\x44\x24\x68";
    auto File = MemoryBuffer::getFile(Input.string());
    ASSERT_TRUE(File);
    for (StringRef Needle : std::array<StringRef, 4>{
             "Nested Exception test... ", "Collided Unwind test... ",
             "__stdio_common_vfprintf", Home}) {
      SCOPED_TRACE(Needle.str());
      const bool FirstFormat = Needle.starts_with("Collided");
      const bool SecondFormat = Needle.starts_with("Nested");
      auto Bytes = (*File)->getBuffer().str();
      size_t At = StringRef(Bytes).find(Needle);
      ASSERT_NE(At, StringRef::npos);
      if (FirstFormat || SecondFormat)
        Bytes.replace(At, 2, "%d");
      else if (Needle == Home)
        Bytes[At + Home.size() - 1] += 8;
      else
        Bytes[At] = 'X';
      SmallString<128> Path;
      int FD;
      ASSERT_FALSE(
          sys::fs::createTemporaryFile("neverd-printf-home", "exe", FD, Path));
      FileRemover Remove(Path);
      raw_fd_ostream OS(FD, true);
      OS << Bytes;
      OS.close();
      ASSERT_FALSE(OS.has_error());
      for (bool LLVMC : {false, true}) {
        SCOPED_TRACE(LLVMC);
        auto Source = decompileToSource(Path.str().str(), 120, {}, LLVMC);
        ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
        const auto [First, Second] = Printed(*Source);
        EXPECT_EQ(StringRef(First).count("no recovered"), FirstFormat ? 1u : 0u)
            << First;
        // The register before a later list is a parameter with a name.  The
        // second print sets none, and only the readable route sees that the
        // callee does not read it.
        EXPECT_EQ(StringRef(Second).count("no recovered"),
                  SecondFormat || (LLVMC && Needle == Home) ? 1u : 0u)
            << Second;
        EXPECT_TRUE(StringRef(First).ends_with(", 0, 0);")) << First;
        EXPECT_TRUE(StringRef(Second).ends_with(", 0, 0);")) << Second;
      }
    }
  }
}

// Two xcpt4 routines forward R1 and R2 only as unnamed register slots
// in a local printf. Neither word is supplied here. The selected view
// still needs the complete forwarding proof from the omitted routines.
TEST(WindowsEHModesCorpus, ARMSelectedCallerKeepsProvenPrintPadding) {
  auto Expectations = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(Expectations))
      << toString(Expectations.takeError());
  auto Artifact = selectUnique(*Expectations,
                               {"xcpt4", "msvc", "arm", "native", true, "o0"});
  ASSERT_TRUE(static_cast<bool>(Artifact)) << toString(Artifact.takeError());
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) / (*Artifact)->Path;
  const std::array<StringRef, 1> Alone{"--func=0x401434"};
  for (bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC);
    auto Source = decompileToSource(Input, 120, Alone, LLVMC);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef Text(*Source);
    const size_t Begin = Text.find("sub_401434(");
    ASSERT_NE(Begin, StringRef::npos);
    for (StringRef Target : {"sub_40353C(", "sub_403CE8("}) {
      const size_t At = Text.find(Target, Begin);
      ASSERT_NE(At, StringRef::npos) << Target.str();
      const StringRef Call = Text.substr(At).split('\n').first;
      EXPECT_TRUE(Call.ends_with(", 0, 0);")) << Call.str();
      EXPECT_FALSE(Call.contains("__builtin_trap")) << Call.str();
    }
  }
}

// A single-function view gathers the handlers the protocol reads, so the
// exit reads the same there as in the whole unit.
TEST(WindowsEHModesCorpus, LocalUnwindExitAgreesAloneAndInTheWholeUnit) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  auto ExpectationOrErr = selectUnique(
      *ExpectationsOrErr, {"xcpt4", "msvc", "x86_64", "fh4", true, "o0"});
  ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
      << toString(ExpectationOrErr.takeError());
  const std::filesystem::path Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      (*ExpectationOrErr)->Path;
  auto WholeOrErr = decompileToSource(Input);
  ASSERT_TRUE(static_cast<bool>(WholeOrErr))
      << toString(WholeOrErr.takeError());
  const std::array<StringRef, 1> Alone{"--func=0x1400011E0"};
  auto AloneOrErr = decompileToSource(Input, 120, Alone);
  ASSERT_TRUE(static_cast<bool>(AloneOrErr))
      << toString(AloneOrErr.takeError());
  const std::string Whole = definitionOf(*WholeOrErr, "0x1400011E0");
  ASSERT_FALSE(Whole.empty());
  EXPECT_EQ(Whole.find("_local_unwind"), std::string::npos) << Whole;
  EXPECT_EQ(definitionOf(*AloneOrErr, "0x1400011E0"), Whole);
}

// The same on ARM64: xcpt4's loop with two nested `__try/__finally`, whose
// `return` and `continue` local-unwind through MSVC's import veneer.  The
// `--func` view, where discovery records no veneer, reads the exits as the
// whole unit does.
TEST(WindowsEHModesCorpus, AArch64LocalUnwindExitAgreesAloneAndInTheWholeUnit) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  auto ExpectationOrErr = selectUnique(
      *ExpectationsOrErr, {"xcpt4", "msvc", "aarch64", "native", false, "o0"});
  ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
      << toString(ExpectationOrErr.takeError());
  const std::filesystem::path Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      (*ExpectationOrErr)->Path;
  auto WholeOrErr = decompileToSource(Input, 240);
  ASSERT_TRUE(static_cast<bool>(WholeOrErr))
      << toString(WholeOrErr.takeError());
  const std::array<StringRef, 1> Alone{"--func=0x140007D68"};
  auto AloneOrErr = decompileToSource(Input, 120, Alone);
  ASSERT_TRUE(static_cast<bool>(AloneOrErr))
      << toString(AloneOrErr.takeError());
  const std::string Whole = definitionOf(*WholeOrErr, "0x140007D68");
  ASSERT_FALSE(Whole.empty());
  EXPECT_EQ(Whole.find("_local_unwind"), std::string::npos) << Whole;
  EXPECT_NE(Whole.find("fallback_regions=0"), std::string::npos) << Whole;
  // The whole unit lays the globals out in their section's bytes; a view of one
  // function names the one it reads.
  auto OneGlobalSpelling = [](const std::string &Source) {
    return std::regex_replace(
        std::regex_replace(
            Source,
            std::regex(
                R"(\*\(u?int32_t \*\)\(uintptr_t\)\(&g_140011000_bytes\.b\[5520\]\))"),
            "G"),
        std::regex(R"(unk_140012590)"), "G");
  };
  EXPECT_EQ(OneGlobalSpelling(definitionOf(*AloneOrErr, "0x140007D68")),
            OneGlobalSpelling(Whole));
}

// xcpt4's O2 loop exits: `return` out of two nested `__try/__finally` and
// `continue` out of the inner one, both local unwinds. The inner and outer
// finally scopes each have two ranges, and the outer one's first range holds
// the loop head. With every exit a jump, the copied `return 1` tail the
// first exit jumped to runs no more; left in place until dead-code
// elimination, its addresses past both ranges split the outer region.
TEST(WindowsEHModesCorpus, LocalUnwindExitsKeepTheirLoopRegionsStructured) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  auto ExpectationOrErr = selectUnique(
      *ExpectationsOrErr, {"xcpt4", "msvc", "x86_64", "fh4", true, "o2"});
  ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
      << toString(ExpectationOrErr.takeError());
  auto OutputOrErr =
      decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                        (*ExpectationOrErr)->Path);
  ASSERT_TRUE(static_cast<bool>(OutputOrErr))
      << toString(OutputOrErr.takeError());
  for (const auto &[Entry, Regions] :
       {std::pair<StringRef, StringRef>{"0x1400037D0",
                                        "=4, fallback_regions=0"},
        {"0x140003870", "=6, fallback_regions=0"}}) {
    const size_t Start =
        OutputOrErr->find(("/* neverd.entry: " + Entry + " */").str());
    ASSERT_NE(Start, std::string::npos) << Entry.str();
    const StringRef Function =
        StringRef(*OutputOrErr)
            .slice(Start, OutputOrErr->find("/* neverd.entry: ", Start + 1));
    EXPECT_TRUE(
        Function.contains(("highir.structured_regions" + Regions).str()))
        << Function.str();
    EXPECT_FALSE(Function.contains("_local_unwind")) << Function.str();
  }
}

// The same two functions through LLVM C, which prints each block inside the
// scopes it runs in. 0x140003870's `__finally`, `__except` and outer
// `__finally` rows guard one range twice over, and both functions leave by
// local unwinds: every row keeps its clause, the inner handler's call runs
// under the `__except` and the outer `__finally` but outside its own scope,
// and the outer handler's call runs outside every scope.
TEST(WindowsEHModesCorpus, LLVMCPlacesLocalUnwindHandlersUnderRepeatedRanges) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  auto ExpectationOrErr = selectUnique(
      *ExpectationsOrErr, {"xcpt4", "msvc", "x86_64", "fh4", true, "o2"});
  ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
      << toString(ExpectationOrErr.takeError());
  auto OutputOrErr =
      decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                            (*ExpectationOrErr)->Path,
                        /*TimeoutSeconds=*/240, {}, /*LLVMC=*/true);
  ASSERT_TRUE(static_cast<bool>(OutputOrErr))
      << toString(OutputOrErr.takeError());
  // Each is declared ahead of its definition, which alone opens a body.
  auto DefinitionOf = [&](StringRef Name) {
    const size_t Start =
        OutputOrErr->find(("\nuint64_t " + Name + "() {\n").str());
    if (Start == std::string::npos)
      return std::string();
    const size_t End = OutputOrErr->find("\n}\n", Start);
    return OutputOrErr->substr(Start, End - Start);
  };
  for (StringRef Name : {"sub_1400037D0", "sub_140003870"}) {
    const std::string Function = DefinitionOf(Name);
    ASSERT_FALSE(Function.empty()) << Name.str();
    EXPECT_FALSE(StringRef(Function).contains("neverd.seh: not lowered"))
        << Function;
    EXPECT_TRUE(StringRef(Function).contains("} __finally {")) << Function;
    EXPECT_FALSE(StringRef(Function).contains("_local_unwind")) << Function;
  }

  const std::string Loop = DefinitionOf("sub_140003870");
  // The inner unwind is now a fallthrough, not a labelled block.
  // Check both paths through the finally. The normal call is after
  // its own clause and still inside the enclosing except and finally.
  const auto [Protected, Resume] =
      StringRef(Loop).split("\nL_bb_3_seh_unwind_seh_cont_seh_unwind:\n");
  ASSERT_FALSE(Resume.empty()) << Loop;
  EXPECT_EQ(occurrencesIn(Protected, "sub_140005DA0();"), 2u) << Loop;
  EXPECT_TRUE(Protected.contains(R"(neverd_seh_normal = 1;
            } __finally {
                if (!neverd_seh_normal) {
                    sub_140005DA0();
                }
            }
            neverd_seh_normal = 0;
            sub_140005DA0();
            neverd_seh_normal = 1;
        } __except (EXCEPTION_EXECUTE_HANDLER) {)"))
      << Loop;
  EXPECT_EQ(occurrencesIn(Protected, "sub_140005DBA();"), 1u) << Loop;
  EXPECT_LT(Protected.find("} __except ("), Protected.rfind("} __finally {"))
      << Loop;
  EXPECT_LT(Protected.rfind("} __finally {"),
            Protected.find("sub_140005DBA();"))
      << Loop;

  const StringRef Outer = Resume.split("\nL_").first;
  EXPECT_TRUE(Outer.starts_with("    sub_140005DBA();\n")) << Outer.str();
  EXPECT_FALSE(Outer.contains("__try")) << Outer.str();
}

// clang-cl's x64 nested_collided at /O0: each scope ends one byte past its
// last call's return address, inside the jump that follows. The runtime
// protects an instruction whose address lies in a range, so printed C takes
// the block that ends with that jump. Before, the jump's block straddled the
// range's last byte and LLVM C printed no __try.
TEST(WindowsEHModesCorpus, LLVMCTakesAClangClRangeEndingInsideAnInstruction) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  auto ExpectationOrErr =
      selectUnique(*ExpectationsOrErr, {"nested_collided", "clang-cl", "x86_64",
                                        "fh3", false, "o0"});
  ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
      << toString(ExpectationOrErr.takeError());
  auto OutputOrErr =
      decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                            (*ExpectationOrErr)->Path,
                        /*TimeoutSeconds=*/240, {}, /*LLVMC=*/true);
  ASSERT_TRUE(static_cast<bool>(OutputOrErr))
      << toString(OutputOrErr.takeError());
  // The definition, whatever its return type: the one line that opens a body.
  const size_t Name = OutputOrErr->find(" sub_1400010C0() {\n");
  ASSERT_NE(Name, std::string::npos) << *OutputOrErr;
  const size_t Start = OutputOrErr->rfind('\n', Name);
  ASSERT_NE(Start, std::string::npos) << *OutputOrErr;
  const std::string Function =
      OutputOrErr->substr(Start, OutputOrErr->find("\n}\n", Start) - Start);
  EXPECT_FALSE(StringRef(Function).contains("neverd.seh: not lowered"))
      << Function;
  EXPECT_TRUE(StringRef(Function).contains("} __except (")) << Function;
  EXPECT_TRUE(StringRef(Function).contains("GetExceptionCode()")) << Function;
}

// xcpt4's Test85 and Test86 at /O2. Test85's three termination handlers end a
// `__try` the compiler split around the return path of a loop, which its ranges
// start and end inside; two of its scopes share one range of those parts and
// differ on the other. Test86's `__except` arm holds a `__try` of its own that
// returns: the local unwind runs out of the arm and past the scopes around it.
TEST(WindowsEHModesCorpus, SplitTriesAndArmsKeepTheirSourceShape) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  auto ExpectationOrErr = selectUnique(
      *ExpectationsOrErr, {"xcpt4", "msvc", "x86_64", "fh4", true, "o2"});
  ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
      << toString(ExpectationOrErr.takeError());
  auto OutputOrErr =
      decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                        (*ExpectationOrErr)->Path);
  ASSERT_TRUE(static_cast<bool>(OutputOrErr))
      << toString(OutputOrErr.takeError());
  const std::string Test85 = definitionOf(*OutputOrErr, "0x140003930");
  ASSERT_FALSE(Test85.empty());
  for (StringRef Handler : {"0x140005E20", "0x140005E4A", "0x140005E74"})
    EXPECT_TRUE(StringRef(Test85).contains(
        ("/* finally handler @ " + Handler + " */").str()))
        << Handler.str() << "\n"
        << Test85;
  const std::string Test86 = definitionOf(*OutputOrErr, "0x140003A10");
  ASSERT_FALSE(Test86.empty());
  EXPECT_EQ(Test86.find("_local_unwind"), std::string::npos) << Test86;
  EXPECT_EQ(occurrencesIn(Test86, "} __finally {"), 4u) << Test86;
  const size_t Arm = Test86.find("} __except (");
  ASSERT_NE(Arm, std::string::npos) << Test86;
  const size_t Inner = Test86.find("__try {", Arm);
  const size_t Clause = Test86.find("} __finally {", Arm);
  ASSERT_NE(Inner, std::string::npos) << Test86;
  EXPECT_LT(Inner, Clause) << Test86;
  // The arm's own `__try` returns past every scope around it.
  const StringRef Body = StringRef(Test86).slice(Inner, Clause);
  EXPECT_TRUE(Body.contains("goto ") || Body.contains("return")) << Test86;
}

/// Whether the `__finally` clause whose brace ends at \p Open holds nothing but
/// a comment.
bool clauseIsOnlyAComment(StringRef Source, size_t Open) {
  StringRef Rest = Source.substr(Open).ltrim();
  if (!Rest.consume_front("/*"))
    return false;
  const size_t End = Rest.find("*/");
  return End != StringRef::npos &&
         Rest.substr(End + 2).ltrim().starts_with("}");
}

// Every termination handler of xcpt4, x64 and ARM, optimized or not, prints as
// real statements in its `__finally`, and the unwinds that leave those clauses
// are the jumps they make: its 90 tests hold every shape the corpus has.
// clang-cl's x86 SEH: an outlined filter and `__finally`, a record in frame
// slots and, at -O0, nothing between functions that says where they start.
TEST(WindowsEHModesCorpus, ClangClX86SehProbePrintsItsTries) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  for (const StringRef Optimization : {StringRef("o0"), StringRef("o2")}) {
    SCOPED_TRACE(Optimization.str());
    const ArtifactSelector Selector{"seh_probe", "clang-cl", "x86",
                                    "native",    true,       Optimization};
    auto ExpectationOrErr = selectUnique(*ExpectationsOrErr, Selector);
    ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
        << toString(ExpectationOrErr.takeError());
    auto OutputOrErr =
        decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                              (*ExpectationOrErr)->Path,
                          /*TimeoutSeconds=*/600);
    ASSERT_TRUE(static_cast<bool>(OutputOrErr))
        << toString(OutputOrErr.takeError());
    const StringRef Source(*OutputOrErr);
    // Both functions of the probe, and the two of the startup code.
    size_t Arms = 0;
    for (size_t At = Source.find("} __except ("); At != StringRef::npos;
         At = Source.find("} __except (", At + 1))
      ++Arms;
    EXPECT_EQ(Arms, 4u);
    EXPECT_TRUE(Source.contains("} __finally {"));
    EXPECT_TRUE(Source.contains("AbnormalTermination()"));
    EXPECT_TRUE(Source.contains("RaiseException"));
    EXPECT_FALSE(Source.contains("unstructured SEH"));
    EXPECT_FALSE(Source.contains("* finally: action @"));
    EXPECT_FALSE(Source.contains("* except: filter @"));
  }
}

// Two outlined filters branch to the same comparison. One jumps forwards
// over alignment bytes, the other backwards from a different frame.
TEST(WindowsEHModesCorpus, TwoFiltersShareAComparisonAcrossPadding) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/clang-cl/x86/native/gs/o2/abi-probe/"
                     "seh_probe-clang-cl-x86-native-gs-o2.exe";
  auto ImageLoader = Loader::create(Input);
  ASSERT_NE(ImageLoader, nullptr);
  auto Image = ImageLoader->load(Input);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  EXPECT_FALSE(Image->hasFunctionSymbolAt(0x401260));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source = decompileToSource(Input, 120, {}, LLVM);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const StringRef Text(*Source);
    EXPECT_FALSE(Text.contains("sub_401260("));
    EXPECT_EQ(Text.count(LLVM ? "== (unsigned)-532541439"
                              : "GetExceptionCode() == 0xE0421001"),
              2u);
  }
}

// The startup code's own frames, which /O2 builds with `__SEH_prolog4`: the
// image entry beside them is no part of them.
TEST(WindowsEHModesCorpus, X86StartupFramesPrintTheirTries) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  for (const bool Cookie : {true, false}) {
    SCOPED_TRACE(Cookie);
    const ArtifactSelector Selector{"seh_probe", "msvc", "x86",
                                    "native",    Cookie, "o2"};
    auto ExpectationOrErr = selectUnique(*ExpectationsOrErr, Selector);
    ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
        << toString(ExpectationOrErr.takeError());
    auto OutputOrErr =
        decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                              (*ExpectationOrErr)->Path,
                          /*TimeoutSeconds=*/600);
    ASSERT_TRUE(static_cast<bool>(OutputOrErr))
        << toString(OutputOrErr.takeError());
    const StringRef Source(*OutputOrErr);
    // The UCRT startup filter takes the SDK's tagged exception pointers.
    const StringRef Startup =
        "__except (_seh_filter_exe(GetExceptionCode(), "
        "(struct _EXCEPTION_POINTERS *)GetExceptionInformation())) {";
    const size_t Arm = Source.find(Startup);
    ASSERT_NE(Arm, StringRef::npos);
    // The arm runs from its handler: whether the app is managed, then
    // `_c_exit()` or `_exit()`.
    size_t End = Arm + Startup.size();
    for (int Depth = 1; End < Source.size() && Depth; ++End)
      Depth += Source[End] == '{' ? 1 : Source[End] == '}' ? -1 : 0;
    const StringRef Body = Source.slice(Arm, End);
    EXPECT_TRUE(Body.contains("_c_exit();")) << Body.str();
    EXPECT_TRUE(Body.contains("_exit(")) << Body.str();
    // `__scrt_is_nonwritable_in_current_image`'s filter.
    EXPECT_TRUE(Source.contains("__except (GetExceptionCode() == 0xC0000005)"));
    EXPECT_FALSE(Source.contains("unstructured SEH"));
  }
}

// A Windows API routine pops its arguments, and a function without a frame
// pointer reads its own through the stack pointer it leaves.
TEST(WindowsEHModesCorpus, X86WinapiCallsPopWhatTheyTake) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  const ArtifactSelector Selector{"xcpt4", "msvc", "x86", "native", true, "o2"};
  auto ExpectationOrErr = selectUnique(*ExpectationsOrErr, Selector);
  ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
      << toString(ExpectationOrErr.takeError());
  auto OutputOrErr =
      decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                            (*ExpectationOrErr)->Path,
                        /*TimeoutSeconds=*/600);
  ASSERT_TRUE(static_cast<bool>(OutputOrErr))
      << toString(OutputOrErr.takeError());
  EXPECT_TRUE(StringRef(*OutputOrErr).contains("(0x7FFF0000, 0x10000, "));
}

TEST(WindowsEHModesCorpus, EveryFinallyClauseOfXcpt4HoldsItsHandlerAsCode) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  for (const ArtifactSelector &Selector :
       {ArtifactSelector{"xcpt4", "msvc", "x86", "native", true, "o2"},
        ArtifactSelector{"xcpt4", "msvc", "x86", "native", true, "o0"},
        ArtifactSelector{"xcpt4", "msvc", "x86_64", "fh4", true, "o2"},
        ArtifactSelector{"xcpt4", "msvc", "x86_64", "fh4", true, "o0"},
        ArtifactSelector{"xcpt4", "msvc", "arm", "native", true, "o2"},
        ArtifactSelector{"xcpt4", "msvc", "arm", "native", true, "o0"},
        ArtifactSelector{"xcpt4", "msvc", "aarch64", "native", true, "o2"},
        ArtifactSelector{"xcpt4", "msvc", "aarch64", "native", true, "o0"},
        ArtifactSelector{"xcpt4", "clang-cl", "aarch64", "native", true,
                         "o2"}}) {
    SCOPED_TRACE(Selector.Architecture.str() + " " +
                 Selector.Optimization.str());
    auto ExpectationOrErr = selectUnique(*ExpectationsOrErr, Selector);
    ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
        << toString(ExpectationOrErr.takeError());
    auto OutputOrErr =
        decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                              (*ExpectationOrErr)->Path,
                          /*TimeoutSeconds=*/600);
    ASSERT_TRUE(static_cast<bool>(OutputOrErr))
        << toString(OutputOrErr.takeError());
    const StringRef Source(*OutputOrErr);
    const StringRef Finally = "__finally {";
    size_t Clauses = 0;
    for (size_t At = Source.find(Finally); At != StringRef::npos;
         At = Source.find(Finally, At + 1)) {
      ++Clauses;
      EXPECT_FALSE(clauseIsOnlyAComment(Source, At + Finally.size()))
          << Source.substr(At, 120).str();
    }
    EXPECT_GT(Clauses, 20u);
    if (Selector.Architecture == "x86_64" && Selector.Optimization == "o2") {
      // test50's finally resumes at mov edx, [rsp+20h], before the
      // comparison. Landing at the test would use a stale or unassigned
      // count when the handler, rather than ordinary control, gets here.
      const StringRef Label = "L_140002696:";
      EXPECT_TRUE(Source.contains("goto L_140002696;"));
      const size_t At = Source.find(Label);
      ASSERT_NE(At, StringRef::npos);
      const StringRef Resume =
          Source.substr(At + Label.size()).ltrim(" \t\r\n;");
      const auto [Load, Rest] = Resume.split(';');
      const auto [Count, Value] = Load.split(" = ");
      EXPECT_TRUE(Value.starts_with("stack_storage.")) << Load.str();
      EXPECT_TRUE(Rest.ltrim().starts_with(
          ("if ((int32_t)" + Count + " != 0xC)").str()));
    }
    // A handler listed in an unstructured region's comment is as far from code.
    EXPECT_FALSE(Source.contains("* finally: action @"));
    // Nothing in the program loops doing nothing: a jump that lands on itself
    // has lost the code it was to run.
    const StringRef Loop = "while (1) {";
    for (size_t At = Source.find(Loop); At != StringRef::npos;
         At = Source.find(Loop, At + 1))
      EXPECT_FALSE(Source.substr(At + Loop.size()).ltrim().starts_with("}"))
          << Source.substr(At, 80).str();
    // A filter's calls are the filter: the test prints as it runs them.
    if (Selector.Architecture == "x86") {
      EXPECT_TRUE(Source.contains("\"filter 1...\""));
      // The startup code's arm runs on past its first branch.
      EXPECT_TRUE(Source.contains("_c_exit()"));
      // No filter is left as a call of its own code, and an arm that starts
      // with a local unwind keeps it.
      EXPECT_FALSE(Source.contains("__except (sub_402901("));
      // The statement that tells Clang a jump left a __try guards nothing.
      const StringRef Try = "__try {", Reset = "__try { } __except (0) { }";
      for (size_t At = Source.find(Try); At != StringRef::npos;
           At = Source.find(Try, At + 1))
        EXPECT_FALSE(!Source.substr(At).starts_with(Reset) &&
                     Source.substr(At + Try.size()).ltrim().starts_with("}"))
            << Source.substr(At, 80).str();
    }
    const StringRef Entry = "/* neverd.entry: ";
    for (size_t At = Source.find(Entry); At != StringRef::npos;) {
      const size_t Next = Source.find(Entry, At + 1);
      const StringRef Function = Source.slice(At, Next);
      if (Function.contains("seh.scope[")) {
        EXPECT_FALSE(Function.contains("_local_unwind(")) << Function.str();
        EXPECT_FALSE(Function.contains("__jump_unwind(")) << Function.str();
      }
      At = Next;
    }
  }
}

// xcpt4's one switch sits in a __finally block. Optimized MSVC x64 emits that
// termination handler as a funclet that reads the selector through its
// establisher frame, sign-extends it before an unsigned 32-bit range check and
// dispatches through an image-relative table its unwind range also covers:
//
//   mov rax, [rbp+40h]; movsxd rcx, dword ptr [rax]; cmp ecx, 5; ja default
//   lea rdx, __ImageBase; mov ecx, [rdx+rcx*4+table]; add rcx, rdx; jmp rcx
//
// Every case is code the handler's recovered body must reach; a listing shows
// unreached bytes as data and C would call the dispatch target instead.
TEST(WindowsEHModesCorpus, RecoversTheMSVCX64TerminationHandlerSwitch) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  const std::filesystem::path CorpusRoot(NEVERD_BINARY_CORPUS_ROOT);
  size_t Artifacts = 0;
  for (const WindowsEHArtifactExpectation &Expectation : *ExpectationsOrErr) {
    if (Expectation.Name != "xcpt4" || Expectation.Toolchain != "msvc" ||
        Expectation.Architecture != "x86_64" ||
        Expectation.Optimization != "o2")
      continue;
    ++Artifacts;
    SCOPED_TRACE(Expectation.Path);
    const std::filesystem::path ArtifactPath = CorpusRoot / Expectation.Path;
    std::unique_ptr<Loader> ImageLoader = Loader::create(ArtifactPath);
    ASSERT_NE(ImageLoader, nullptr);
    auto ImageOrErr = ImageLoader->load(ArtifactPath);
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << toString(ImageOrErr.takeError());
    std::set<va_t> Handlers;
    for (const ExceptionFunction &Function :
         ImageOrErr->ExceptionMetadata.Functions)
      if (Function.SEH)
        for (const SEHScopeRecord &Scope : Function.SEH->Scopes)
          if (Scope.Kind == SEHScopeKind::Finally && Scope.FilterOrFinallyVA)
            Handlers.insert(Scope.FilterOrFinallyVA);
    ASSERT_FALSE(Handlers.empty());
    size_t Switches = 0;
    for (va_t Handler : Handlers) {
      const ExceptionFunction *Unwind =
          ImageOrErr->ExceptionMetadata.findFunction(Handler);
      if (!Unwind || Unwind->CodeRange.Begin != Handler)
        continue;
      Decoder Dec;
      ASSERT_TRUE(Dec.init(Arch::X64));
      CFGBuilder Builder;
      const LowFunc Low =
          Builder.build(*ImageOrErr, Dec, Handler,
                        "corpus_x64_finally_" + llvm::utohexstr(Handler));
      for (const JumpTable &Table : Low.JumpTables) {
        if (Table.AnalysisOnly)
          continue;
        ++Switches;
        SCOPED_TRACE("dispatch 0x" + llvm::utohexstr(Table.InsnAddr));
        EXPECT_TRUE(Table.IsPEImageRelativeRVA);
        ASSERT_EQ(Table.Targets.size(), 6u);
        EXPECT_EQ(
            std::set<va_t>(Table.Targets.begin(), Table.Targets.end()).size(),
            6u);
        for (va_t Target : Table.Targets) {
          EXPECT_TRUE(Unwind->CodeRange.contains(Target))
              << "0x" << llvm::utohexstr(Target);
          EXPECT_TRUE(llvm::any_of(
              Low.Blocks,
              [&](const LowBlock &Block) { return Block.StartAddr == Target; }))
              << "0x" << llvm::utohexstr(Target);
        }
        for (const JumpTableStorageRange &Storage : Table.StorageRanges)
          EXPECT_TRUE(Unwind->CodeRange.contains(Storage.BaseAddr))
              << "0x" << llvm::utohexstr(Storage.BaseAddr);
      }
      EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    }
    EXPECT_EQ(Switches, 1u);
  }
  // Visual Studio 2019, 2022 and 2026 each built FH3/FH4 with and without /GS.
  EXPECT_EQ(Artifacts, 12u);
}

TEST(WindowsEHModesCorpus, Xcpt4FilterCallbacksAreTheirExceptExpressions) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  for (const StringRef Optimization : {"o0", "o2"}) {
    SCOPED_TRACE(Optimization.str());
    auto ExpectationOrErr = selectUnique(
        *ExpectationsOrErr,
        ArtifactSelector{"xcpt4", "msvc", "x86_64", "fh4", true, Optimization});
    ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
        << toString(ExpectationOrErr.takeError());
    auto OutputOrErr =
        decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                              (*ExpectationOrErr)->Path,
                          /*TimeoutSeconds=*/600);
    ASSERT_TRUE(static_cast<bool>(OutputOrErr))
        << toString(OutputOrErr.takeError());
    const StringRef Source(*OutputOrErr);
    if (Optimization == "o0") {
      // Every /O0 filter callback reads only what its parent's code names, so
      // none is left as a call of the callback with one of its two arguments.
      EXPECT_FALSE(Source.contains("(GetExceptionInformation()))"));
      continue;
    }
    // test58's filter in its termination handler reads the Counter the
    // handler's frame homed: `__except (Counter)` in the source.
    const size_t Handler = Source.find("void sub_140005521(");
    ASSERT_NE(Handler, StringRef::npos);
    const StringRef Function =
        Source.slice(Handler, Source.find("\n}\n", Handler));
    EXPECT_TRUE(Function.contains("__except (*(uint32_t *)(arg1 + 0x20))"))
        << Function.str();
  }
}

// xcpt4's x86 /Od function at 0x405AE0 is two `__finally` scopes inside an
// `__except` whose arm resumes where its try falls through.  The arm's jump
// is one the first pass over the function still keeps and the pass that
// knows the printed frame leaves out; the label that jump asked for goes
// with it, so the function prints with neither.
TEST(WindowsEHModesCorpus, ALabelGoesWithTheJumpThatAskedForIt) {
  auto ExpectationsOrErr = loadExpectations();
  ASSERT_TRUE(static_cast<bool>(ExpectationsOrErr))
      << toString(ExpectationsOrErr.takeError());
  auto ExpectationOrErr = selectUnique(
      *ExpectationsOrErr, {"xcpt4", "msvc", "x86", "native", true, "o0"});
  ASSERT_TRUE(static_cast<bool>(ExpectationOrErr))
      << toString(ExpectationOrErr.takeError());
  auto OutputOrErr =
      decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                            (*ExpectationOrErr)->Path,
                        /*TimeoutSeconds=*/240);
  ASSERT_TRUE(static_cast<bool>(OutputOrErr))
      << toString(OutputOrErr.takeError());
  const std::string Function = definitionOf(*OutputOrErr, "0x405AE0");
  ASSERT_FALSE(Function.empty());
  EXPECT_TRUE(StringRef(Function).contains("} __except (")) << Function;
  EXPECT_EQ(occurrencesIn(Function, "} __finally {"), 2u) << Function;
  EXPECT_FALSE(StringRef(Function).contains("goto ")) << Function;
  EXPECT_FALSE(StringRef(Function).contains("\nL_")) << Function;
}

/// The C of the whole image \p Selector names, from either backend; empty,
/// with a failure, when there is none.
std::string sourceOf(const ArtifactSelector &Selector, bool LLVMC) {
  auto ExpectationsOrErr = loadExpectations();
  if (!ExpectationsOrErr) {
    ADD_FAILURE() << toString(ExpectationsOrErr.takeError());
    return {};
  }
  auto ExpectationOrErr = selectUnique(*ExpectationsOrErr, Selector);
  if (!ExpectationOrErr) {
    ADD_FAILURE() << toString(ExpectationOrErr.takeError());
    return {};
  }
  auto OutputOrErr =
      decompileToSource(std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                            (*ExpectationOrErr)->Path,
                        /*TimeoutSeconds=*/600, {}, LLVMC, "c");
  if (!OutputOrErr) {
    ADD_FAILURE() << toString(OutputOrErr.takeError());
    return {};
  }
  return *OutputOrErr;
}

TEST(WindowsEHModesCorpus, ReturningAFilterDecisionDoesNotExitTheOuterTry) {
  const std::string C =
      sourceOf({"xcpt4", "msvc", "x86", "native", true, "o2"}, false);
  ASSERT_FALSE(C.empty());
  const std::string Body = definitionOf(C, "0x401270");
  const StringRef Function(Body);
  ASSERT_EQ(Function.count("__try {"), 2u) << Body;
  EXPECT_TRUE(Function.contains("} __except (GetExceptionCode() == arg0)"))
      << Body;
  EXPECT_EQ(Function.count("} __finally {"), 1u) << Body;
  EXPECT_TRUE(Function.contains("finally handler @ 0x40131E")) << Body;
  EXPECT_FALSE(StringRef(C).contains("sub_40131E("));
}

/// The definition of `sub_<Address>` in \p Source, from the comments that
/// lead it to its closing brace; empty, with a failure, when there is none.
StringRef functionIn(StringRef Source, StringRef Address) {
  const std::string Name = (" sub_" + Address + "(").str();
  for (size_t At = Source.find(Name); At != StringRef::npos;
       At = Source.find(Name, At + 1)) {
    const size_t LineEnd = Source.find('\n', At);
    if (LineEnd == StringRef::npos || Source[LineEnd - 1] != '{' ||
        Source.substr(0, At).rsplit('\n').second.starts_with(" "))
      continue;
    const size_t Lead = Source.substr(0, At).rfind("\n\n");
    const size_t End = Source.find("\n}\n", LineEnd);
    if (End != StringRef::npos)
      return Source.slice(Lead == StringRef::npos ? 0 : Lead + 2, End + 3);
  }
  ADD_FAILURE() << "no definition of sub_" << Address.str();
  return {};
}

// In xcpt4 test 29, InterlockedAdd(p, 0) on 0xfff must still issue its
// exclusive word access. A plain load there raises a different exception.
TEST(WindowsEHModesCorpus, ThumbExclusiveAddOfZeroStillRetries) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/arm/native/gs/o2/windows-seh-tests/"
      "xcpt4-msvc-arm-native-gs-o2.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source =
        decompileToSource(Input.string(), 120, {"--func=0x4012A8"}, LLVM);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    const auto Body = functionIn(*Source, "4012A8");
    const auto [Before, Loop] = Body.split("__builtin_arm_ldrex(");
    const auto [Value, After] = Loop.split("__builtin_arm_strex(");
    EXPECT_EQ(Before.count("__dmb("), 1u) << Body.str();
    EXPECT_TRUE(Value.starts_with("(const volatile uint32_t *)")) << Body.str();
    EXPECT_TRUE(After.starts_with("(uint32_t)")) << Body.str();
    EXPECT_EQ(After.count("__dmb("), 1u) << Body.str();
    EXPECT_TRUE(Body.contains("while (")) << Body.str();
  }
}

TEST(WindowsEHModesCorpus, Win32InitializerSlotsLinkToTheTranslatedCode) {
  const auto Input = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                     "corpus/windows-eh/msvc/x86/native/gs/o2/abi-probe/"
                     "seh_probe-msvc-x86-native-gs-o2.exe";
  // The C and C++ initializer ranges contain three non-null pointers.
  // Their HIGHLOW records identify the address of each translated routine.
  constexpr uint64_t Base = 0x400000;
  constexpr uint64_t End = 0x30ec;
  const auto Bytes = originalImageBytes(Input.string(), Base, End);
  ASSERT_TRUE(Bytes);
  const auto Slots = originalImagePointers(Input.string(), Base, End, *Bytes);
  ASSERT_TRUE(Slots);
  auto Source = decompileToSource(Input, 120, {}, /*LLVMC=*/true, "c");
  ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
  std::map<uint64_t, std::string> Functions;
  originalImageCodeSlots(*Source, Functions);
  for (const auto &[Slot, Target] : std::map<uint64_t, uint64_t>{
           {0x30d8, 0x1340}, {0x30e4, 0x128d}, {0x30e8, 0x1338}}) {
    SCOPED_TRACE(Slot);
    EXPECT_TRUE(llvm::is_contained(*Slots, std::make_pair(Slot, Target)));
    EXPECT_EQ(Functions[Base + Slot], "_sub_" + utohexstr(Base + Target));
    EXPECT_EQ(StringRef(*Source).count("0x" + utohexstr(Base + Slot) + "="),
              1u);
  }
  const auto Cut = originalImagePointers(Input.string(), Base, End - 1,
                                         Bytes->substr(0, End - 1));
  ASSERT_TRUE(Cut);
  for (const auto &Pointer : *Cut)
    EXPECT_NE(Pointer.first, 0x30e8u);
}

TEST(WindowsEHModesCorpus, ThumbEmptyFinallyKeepsOnlyItsParentContinuation) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/arm/native/gs/o2/windows-seh-tests/"
      "xcpt4-msvc-arm-native-gs-o2.exe";
  auto Reader = Loader::create(Input);
  ASSERT_TRUE(Reader);
  auto Image = Reader->load(Input);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  const auto *Parent = Image->ExceptionMetadata.findFunctionEntry(0x401308);
  ASSERT_TRUE(Parent && Parent->SEH);
  constexpr va_t Handler = 0x4041e0;
  // The optimizer inlined the normal exit at 0x40211e. Its empty range
  // must not invoke the outlined handler, even though the handler itself
  // still carries a local unwind back to 0x402124.
  EXPECT_TRUE(coff_loader::isEmptySEHFinally(*Image, *Parent, Handler));
  EXPECT_FALSE(coff_loader::isEmptySEHFinally(*Image, *Parent, Handler + 2));
  EXPECT_FALSE(coff_loader::isEmptySEHFinally(*Image, *Parent, 0x4041fc));
  for (const auto &Scope : Parent->SEH->Scopes) {
    EXPECT_NE(Scope.FilterOrFinallyVA, Handler);
    EXPECT_TRUE(Scope.GuardedRange.isValid());
  }
  auto Output = decompileToSource(Input, 600, {}, true);
  ASSERT_TRUE(static_cast<bool>(Output)) << toString(Output.takeError());
  EXPECT_FALSE(
      StringRef(*Output).contains("neverd.not-decompiled: sub_4041E0"));
  const StringRef Body = functionIn(*Output, "4041E0");
  EXPECT_TRUE(Body.contains("return 0x402124;")) << Body.str();
  EXPECT_FALSE(Body.contains("__jump_unwind("));
  const StringRef Owner = functionIn(*Output, "401308");
  EXPECT_FALSE(Owner.contains("sub_4041E0("));
  EXPECT_TRUE(Owner.contains("sub_4041FC("));
}

// The lookup routine saves LR in its unwind record. Every failed lookup
// breaks into the debugger, then rejoins the path to the same tail call.
TEST(WindowsEHModesCorpus, Arm64DebugBreakReachesTheDeclaredTailEpilog) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/clang-cl/aarch64/native/gs/o2/"
      "windows-seh-tests/xframe_eh_exe-clang-cl-aarch64-native-gs-o2.exe";
  auto Reader = Loader::create(Input);
  ASSERT_TRUE(Reader);
  auto Image = Reader->load(Input);
  ASSERT_TRUE(static_cast<bool>(Image)) << toString(Image.takeError());
  constexpr va_t Entry = 0x140001000, Branch = 0x14000110c;
  auto Check = [&](bool Tail) {
    Decoder Dec;
    ASSERT_TRUE(Dec.init(*Image));
    CFGBuilder Builder;
    Builder.setAnalysisRecoveryEnabled(true);
    const auto Low = Builder.build(*Image, Dec, Entry);
    ASSERT_TRUE(Low.hasCompleteLiftCoverage());
    bool Call = false, Jump = false;
    for (const auto &B : Low.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Addr == Branch) {
          Call |= Op.Opcode == NdOp::INDIR_CALL;
          Jump |= Op.Opcode == NdOp::INDIR_BR;
        }
    EXPECT_EQ(Call, Tail);
    EXPECT_EQ(Jump, !Tail);
  };
  Check(true);
  auto Replace = [&](va_t At, uint32_t Word) {
    SCOPED_TRACE(At);
    SCOPED_TRACE(Word);
    const auto *Bytes = Image->readVA(At, sizeof(Word));
    ASSERT_NE(Bytes, nullptr);
    const uint32_t Old = readLE<uint32_t>(Bytes);
    ASSERT_NE(Old, Word);
    uint8_t Buffer[sizeof(Word)];
    writeLE(Buffer, Word);
    ASSERT_TRUE(Image->writeVA(At, Buffer, sizeof(Buffer)));
    Check(false);
    writeLE(Buffer, Old);
    ASSERT_TRUE(Image->writeVA(At, Buffer, sizeof(Buffer)));
  };
  Replace(0x14000101c, 0x910003e2); // mov x2, sp: pass the frame out
  Replace(0x14000102c, 0xd4210000); // brk #0x800: not a Windows debug break
  Replace(0x1400010ec, 0x390043e8); // strb w8, [sp, #16]: partial overlap
  Replace(0x140001104, 0xf9400ffe); // ldr lr, [sp, #24]: another slot
  Replace(0x140001108, 0xa8c153f3); // ldp x19, x20, [sp], #16: short pop
  Image->BytePatchRanges.emplace_back(Entry, 4);
  Check(false);
  Image->BytePatchRanges.clear();
  auto &Functions = Image->ExceptionMetadata.Functions;
  auto EH = llvm::find_if(Functions, [&](const ExceptionFunction &F) {
    return F.CodeRange.Begin == Entry;
  });
  ASSERT_NE(EH, Functions.end());
  ASSERT_EQ(EH->Epilogs.size(), 1u);
  // Replacing the native program invalidates the cached decode as well.
  ASSERT_NE(EH->UnwindInfoVA, 0u);
  ASSERT_GE(EH->NativeUnwindBytes.size(), 2 * sizeof(uint32_t));
  ASSERT_NE(EH->RuntimeFunctionRVA, 0u);
  Replace(Image->Base + EH->RuntimeFunctionRVA,
          uint32_t(Entry - Image->Base) + 4);
  const uint32_t Scope =
      readLE<uint32_t>(EH->NativeUnwindBytes.data() + sizeof(uint32_t));
  Replace(EH->UnwindInfoVA + sizeof(uint32_t), Scope + 1);
  // Even matching raw bytes do not validate a stale normalized scope.
  auto *RawScope = EH->NativeUnwindBytes.data() + sizeof(uint32_t);
  writeLE(RawScope, Scope + 1);
  Replace(EH->UnwindInfoVA + sizeof(uint32_t), Scope + 1);
  writeLE(RawScope, Scope);
  auto &Exit = EH->Epilogs.front();
  Exit.StartOffset += 4;
  Check(false);
  Exit.StartOffset -= 4;
  ASSERT_FALSE(Exit.Operations.empty());
  Exit.Operations.front().StackOffset += 8;
  Check(false);
  Exit.Operations.front().StackOffset -= 8;
  Check(true);
  // Move the save and restore together. The fresh native unwind
  // program must agree too, even when both decoded operations agree.
  ASSERT_EQ(EH->NativeUnwindBytes.size(), 12u);
  ASSERT_EQ(EH->NativeUnwindBytes[9], 0xc2);
  ASSERT_FALSE(EH->UnwindOperations.empty());
  EH->UnwindOperations.front().StackOffset += 8;
  Exit.Operations.front().StackOffset += 8;
  uint8_t Buffer[sizeof(uint32_t)];
  writeLE<uint32_t>(Buffer, 0xf9000ffe); // str lr, [sp, #24]
  ASSERT_TRUE(Image->writeVA(Entry + 4, Buffer, sizeof(Buffer)));
  writeLE<uint32_t>(Buffer, 0xf9400ffe); // ldr lr, [sp, #24]
  ASSERT_TRUE(Image->writeVA(0x140001104, Buffer, sizeof(Buffer)));
  Check(false);
  EH->NativeUnwindBytes[9] = 0xc3;
  ASSERT_TRUE(
      Image->writeVA(EH->UnwindInfoVA + 9, &EH->NativeUnwindBytes[9], 1));
  Check(true);
}

TEST(WindowsEHModesCorpus, Arm64DebugBreakKeepsTheResolvedCallbackInBothViews) {
  for (bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC);
    const auto Text = sourceOf(
        {"xframe_eh_exe", "clang-cl", "aarch64", "native", false, "o2"}, LLVMC);
    const auto Body = functionIn(Text, "140001000");
    ASSERT_FALSE(Body.empty());
    EXPECT_TRUE(Body.contains("brk #0xF000"));
    EXPECT_TRUE(Body.contains("setup_data_dll"));
    EXPECT_TRUE(Body.rsplit("setup_data_dll")
                    .second.contains("__neverd_aarch64_raw_call("));
    EXPECT_FALSE(Body.contains("__builtin_trap"));
  }
}

TEST(WindowsEHModesCorpus, Arm64CallbackBeforeASavedPointerSlot) {
  const auto Input =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/aarch64/native/gs/o2/"
      "windows-seh-tests/xframe_eh_exe-msvc-aarch64-native-gs-o2.exe";
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    auto Source = decompileToSource(Input, 120, {}, LLVM);
    ASSERT_TRUE(static_cast<bool>(Source)) << toString(Source.takeError());
    StringRef Text(*Source);
    // The callback starts precisely at the end of a different function.
    // Recompilation preserves neither adjacency nor the length of its code.
    EXPECT_FALSE(functionIn(Text, "140001A00").empty());
    const StringRef Caller = functionIn(Text, "140001428");
    EXPECT_TRUE(Caller.contains("sub_140001A00"));
    EXPECT_FALSE(Caller.contains("sub_1400019B8) + 0x48"));
    EXPECT_FALSE(Caller.contains("(uint64_t)0x140001A00"));
  }
}

// A scope table guards address ranges.  Whatever order the compiler gave the
// code, every one of them is a `__try` in the C: a scope that is left out is a
// handler that never runs.
TEST(WindowsEHModesCorpus, EveryScopeTableEntryIsATry) {
  for (const ArtifactSelector &Selector :
       {ArtifactSelector{"xcpt4", "msvc", "x86_64", "fh3", false, "o0"},
        ArtifactSelector{"xcpt4", "msvc", "x86_64", "fh4", true, "o2"},
        ArtifactSelector{"xcpt4", "msvc", "x86_64", "fh4", true, "o0", 2026},
        ArtifactSelector{"seh_probe", "clang-cl", "x86_64", "fh3", true, "o2"},
        ArtifactSelector{"xframe_eh_exe", "msvc", "x86_64", "fh4", true, "o2"},
        ArtifactSelector{"xcpt4", "msvc", "aarch64", "native", false, "o0"},
        ArtifactSelector{"xcpt4", "msvc", "aarch64", "native", true, "o2"},
        ArtifactSelector{"xcpt4", "clang-cl", "aarch64", "native", false, "o0"},
        ArtifactSelector{"xcpt4", "clang-cl", "aarch64", "native", false, "o2"},
        ArtifactSelector{"xcpt4", "clang-cl", "aarch64", "native", true, "o2"},
        ArtifactSelector{"xcpt4", "msvc", "arm", "native", false, "o2"},
        ArtifactSelector{"xcpt4", "msvc", "arm", "native", true, "o0"}}) {
    SCOPED_TRACE(Selector.Name.str() + " " + Selector.Toolchain.str() + " " +
                 Selector.Architecture.str() + " " +
                 (Selector.SecurityCookie ? "gs " : "no-gs ") +
                 Selector.Optimization.str());
    const std::string HighC = sourceOf(Selector, /*LLVMC=*/false);
    EXPECT_FALSE(StringRef(HighC).contains("neverd.not-decompiled"));
    const StringRef Header = "/* neverd.exception: ";
    unsigned Tables = 0;
    for (size_t At = HighC.find(Header.str()); At != std::string::npos;
         At = HighC.find(Header.str(), At + 1)) {
      const StringRef Comment =
          StringRef(HighC).substr(At, HighC.find("*/", At) - At);
      if (!Comment.contains("seh.scope["))
        continue;
      ++Tables;
      EXPECT_TRUE(Comment.contains("fallback_regions=0\n")) << Comment.str();
    }
    EXPECT_GT(Tables, 3u);
    // A filter runs while its `__try` is suspended and reads the parent's
    // frame, whose address a guarded epilogue that cannot fault gives up.
    if (Selector.Toolchain == "clang-cl")
      EXPECT_FALSE(StringRef(HighC).contains("no recovered semantics"));
    const std::string LLVMC = sourceOf(Selector, /*LLVMC=*/true);
    EXPECT_FALSE(StringRef(LLVMC).contains("neverd.seh: not lowered"));
    EXPECT_FALSE(StringRef(LLVMC).contains("neverd.not-decompiled"));
  }
}

// Each pair of crossing filters in these functions guards one more byte
// of the other range. Check the actual filter call in the parent. Counting
// clauses in the unit would include filters from unrelated functions.
TEST(WindowsEHModesCorpus, Arm64CrossingFiltersKeepTheirHandlersInLLVMC) {
  auto Check = [](StringRef Text, StringRef Entry, StringRef Filter) {
    SCOPED_TRACE(Entry.str());
    const auto Body = Text.split(("code=[0x" + Entry + ",").str())
                          .second.split("\n}\n")
                          .first;
    ASSERT_TRUE(Body.contains("__try {"));
    EXPECT_TRUE(Body.contains(("} __except (sub_" + Filter + "(").str()));
    EXPECT_TRUE(Body.contains("} __finally {"));
    EXPECT_FALSE(Body.contains("neverd.seh: not lowered"));
  };
  for (bool GS : {false, true}) {
    SCOPED_TRACE(GS);
    const auto Source = [GS](StringRef Name) {
      return sourceOf({Name, "clang-cl", "aarch64", "native", GS, "o2"},
                      /*LLVMC=*/true);
    };
    const std::string Tests = Source("xcpt4");
    Check(Tests, "140001424", GS ? "140003040" : "140003024");
    Check(Tests, GS ? "14000358C" : "140003570",
          GS ? "1400035E0" : "1400035C4");
    const std::string Dll = Source("xframe_eh_dll");
    Check(Dll, "18000104C", "1800010B8");
    Check(Dll, "180001104", "180001184");
    Check(Source("xframe_eh_exe"), "140001258", "140001218");
  }
}

TEST(WindowsEHModesCorpus, ClangClX86NestedFiltersKeepTheRegisteredFrame) {
  for (bool GS : {false, true})
    for (StringRef Opt : {"o0", "o2"}) {
      SCOPED_TRACE(GS);
      SCOPED_TRACE(Opt.str());
      const auto Text =
          sourceOf({"nested_collided", "clang-cl", "x86", "native", GS, Opt},
                   /*LLVMC=*/true);
      const auto Body = functionIn(Text, Opt == "o0" ? "4012F0" : "401270");
      EXPECT_FALSE(Body.contains("neverd.seh: not lowered"));
      EXPECT_GE(Body.count("} __except ("), 2u);
      EXPECT_EQ(Body.count("GetExceptionInformation(), &frame"),
                Body.count("} __except ("));
    }
}

/// Whether \p Source holds each of \p Parts after the one before it.
testing::AssertionResult holdsInOrder(StringRef Source,
                                      ArrayRef<StringRef> Parts) {
  size_t At = 0;
  for (StringRef Part : Parts) {
    At = Source.find(Part, At);
    if (At == StringRef::npos)
      return testing::AssertionFailure()
             << "no `" << Part.str() << "` in its place\n"
             << Source.str();
    At += Part.size();
  }
  return testing::AssertionSuccess();
}

// `setjmp` takes the frame a `longjmp` unwinds to.  The C passes its own
// frame there: the parent's stack pointer would name a frame that is not on
// the stack, and the unwind would run off its end.
TEST(WindowsEHModesCorpus, SetjmpNamesTheFrameALongjmpUnwindsTo) {
  for (StringRef Architecture : {"x86_64", "aarch64", "arm"})
    for (bool LLVMC : {false, true}) {
      SCOPED_TRACE(Architecture.str());
      SCOPED_TRACE(LLVMC);
      const bool X64 = Architecture == "x86_64";
      const std::string Source = sourceOf(
          {"xcpt4", "msvc", Architecture, X64 ? "fh3" : "native", false, "o0"},
          LLVMC);
      SmallVector<StringRef, 0> Lines;
      StringRef(Source).split(Lines, '\n');
      unsigned Declared = 0, Calls = 0;
      for (size_t I = 0; I < Lines.size(); ++I) {
        const StringRef Line = Lines[I];
        if (!Line.contains("__intrinsic_setjmpex(") ||
            Line.contains("return ")) // The import thunk only passes it on.
          continue;
        if (!Line.starts_with(" ")) {
          ++Declared;
          EXPECT_TRUE(Line.contains("__attribute__((returns_twice))"))
              << Line.str();
          continue;
        }
        ++Calls;
        if (!LLVMC) {
          EXPECT_TRUE(
              Line.contains(X64 ? ", (uint64_t)__builtin_frame_address(0)))"
                                : "__builtin_sponentry())"))
              << Line.str();
        } else if (!Line.contains(", establisher")) {
          // An ARM call passes entry SP through a temporary. The name of
          // the buffer's frame in the first argument says nothing about it.
          ASSERT_EQ(Architecture, "arm");
          ASSERT_GT(I, 0u);
          const auto [Value, Read] = Lines[I - 1].trim().split(" = ");
          ASSERT_TRUE(Read.starts_with("llvm_entry_sp") &&
                      Read.ends_with("();"))
              << Lines[I - 1].str();
          EXPECT_TRUE(Line.ends_with((", (uint32_t)" + Value + ");").str()))
              << Line.str();
        }
      }
      EXPECT_EQ(Declared, 1u);
      EXPECT_GE(Calls, 7u);
      if (LLVMC)
        EXPECT_TRUE(StringRef(Source).contains(
            X64 ? "= __builtin_frame_address(0);"
                : "__asm__(\"llvm.sponentry.p0\");"));
    }
}

// A `longjmp` into a frame with destructors runs those between the state of
// the call and that of the `setjmp`.  The frame's table says which state each
// `setjmp` was in.  A frame that only destroys has a GS record without the
// search bit, which is a complete record too.
TEST(WindowsEHModesCorpus, ASetjmpInACxxStateHasItsEntryInTheTable) {
  for (bool Guarded : {false, true})
    for (bool LLVMC : {false, true}) {
      SCOPED_TRACE(Guarded);
      SCOPED_TRACE(LLVMC);
      const std::string Text =
          sourceOf({"xcpt4", "msvc", "x86_64", "fh3", Guarded, "o0"}, LLVMC);
      const StringRef Source(Text);
      EXPECT_FALSE(Source.contains("#error \"__GSHandlerCheck_EH"));
      EXPECT_EQ(Source.contains("ehandler=0, uhandler=1"), Guarded);
      EXPECT_EQ(Source.contains("neverd_eh_msvc_invoke_gs("), Guarded);
      const size_t Table = Source.find(LLVMC ? "_eh_jumps[1] = {0};"
                                             : "_eh_jumps[] = {{0, 0}};");
      ASSERT_NE(Table, StringRef::npos);
      const StringRef Name = Source.substr(0, Table).rsplit(' ').second;
      EXPECT_TRUE(Source.contains((", " + Name + "_eh_jumps, 1};").str()));
      EXPECT_TRUE(Source.contains(
          LLVMC ? (", " + Name + "_eh_jumps, __intrinsic_setjmpex);").str()
                : ("(void *)((uint64_t)__builtin_frame_address(0)), &" + Name +
                   "_eh_jumps[0], (void *)__intrinsic_setjmpex)")
                      .str()));
    }
}

// Test85: `while (Counter) { __try { __try { ... } __finally { ... } ... }`
// with the loop's head at the start of an outer `__finally` scope.  The
// machine goes round without leaving that scope; a loop around the `__try`
// would run its handler each time.
TEST(WindowsEHModesCorpus, ALoopInsideAFinallyScopeStaysInItsTry) {
  const std::string Source = sourceOf(
      {"xcpt4", "msvc", "x86_64", "fh3", false, "o0"}, /*LLVMC=*/false);
  // The zero-counter exit precedes the nested tries. The retry in
  // the inner try is explicit; after __leave the loop repeats by
  // falling through, still inside the same outer try.
  const StringRef Function = functionIn(Source, "140004700");
  EXPECT_EQ(Function.count("break;"), 1u) << Function.str();
  EXPECT_EQ(Function.count("continue;"), 1u) << Function.str();
  EXPECT_TRUE(holdsInOrder(
      Function,
      {"__neverd_seh_held __neverd_seh_general\nint64_t sub_140004700(",
       "    __try {\n        __try {\n            __neverd_seh_hold();\n"
       "            __try {\n                while (1) {\n"
       "                    __neverd_seh_edge();\n                    if (",
       " == 0) {\n                        break;\n                    }\n"
       "                    __try {",
       "__try {", "== 10) {", "goto L_140004824;",
       "} __except (EXCEPTION_EXECUTE_HANDLER) {", " == 1) {", "continue;",
       "} __finally {", "if (AbnormalTermination()) {",
       "} __except (EXCEPTION_EXECUTE_HANDLER) {",
       "__leave;\n                    }\n                }\n"
       "            } __finally {",
       "if (AbnormalTermination()) {",
       "        } __except (EXCEPTION_EXECUTE_HANDLER) {", "    } __finally {",
       "if (AbnormalTermination()) {", "L_140004824:"}));
  // Its handlers count through pointers that a fault must not lose, in LLVM C
  // too.
  EXPECT_TRUE(
      functionIn(sourceOf({"xcpt4", "msvc", "x86_64", "fh3", false, "o0"},
                          /*LLVMC=*/true),
                 "140004700")
          .contains("__neverd_seh_held __neverd_seh_general\nuint64_t "
                    "sub_140004700("));
}

// Test84: the body of the inner `__try` leaves both tries, so its handler
// always runs with an abnormal termination.  Clang answers 0 there to
// `AbnormalTermination()`, and so the C does not ask.
TEST(WindowsEHModesCorpus, AHandlerThatIsNeverRunNormallyDoesNotAsk) {
  const std::string Source =
      sourceOf({"xcpt4", "msvc", "x86_64", "fh3", false, "o0", 2019},
               /*LLVMC=*/false);
  const StringRef Function = functionIn(Source, "1400045E0");
  EXPECT_EQ(Function.count("AbnormalTermination()"), 1u) << Function.str();
  // Nothing in it is read after a handler that only a fault enters.
  EXPECT_FALSE(Function.contains("__neverd_seh_"));
  const std::string Body = Function.str();
  std::smatch Update;
  ASSERT_TRUE(std::regex_search(
      Body, Update,
      std::regex(
          R"((\w+) = \*\(uint32_t \*\)arg0;\n            \*\(int32_t \*\)arg0 = \1 \+ 1;)")))
      << Body;
  EXPECT_TRUE(holdsInOrder(
      Function,
      {"            v2 = 0;\n            goto L_140004641;\n"
       "        } __finally {\n"
       "            /* finally handler @ 0x140007D9A */\n",
       Update.str(),
       "    } __finally {\n        /* finally handler @ 0x140007DB8 */\n"
       "        if (AbnormalTermination()) {",
       "L_140004641:"}));
}

// Test85 of an ARM64 image has a try whose exits differ: one runs both
// handlers, one the inner alone and goes round the loop, and the body's end
// neither.
TEST(WindowsEHModesCorpus, EachExitOfNestedTriesRunsTheHandlersItMust) {
  const std::string Source = sourceOf(
      {"xcpt4", "msvc", "aarch64", "native", true, "o2"}, /*LLVMC=*/false);
  EXPECT_TRUE(holdsInOrder(
      functionIn(Source, "140003F78"),
      {"while (1) {", "t0 = 0;\n            __try {\n                __try {",
       "== 10) {\n                        goto L_140003FB8;",
       "== 1) {\n                        t0 = 1;\n"
       "                        goto L_100000140003FA4;",
       "} __finally {", "if (AbnormalTermination()) {",
       "L_100000140003FA4:\n                if (t0) {\n"
       "                    __leave;",
       "t0 = 2;\n                __leave;\n            } __finally {",
       "if (AbnormalTermination()) {",
       "if (t0 == 1 || t0 == 2) {\n                continue;\n"
       "            }\nL_140003FB8:",
       "return 1;"}));
}

// A termination handler that unwinds on its own ends the unwind that called
// it, for a place in the parent.  In LLVM C it is a function of its own,
// which returns where that is, and 0 where it only ends.
TEST(WindowsEHModesCorpus, LLVMCHandlersReturnWhereTheirOwnUnwindWent) {
  const std::string Source =
      sourceOf({"xcpt4", "msvc", "x86_64", "fh3", false, "o0", 2019},
               /*LLVMC=*/true);
  const StringRef Handler = functionIn(Source, "1400073C4");
  EXPECT_FALSE(Handler.contains("local_unwind")) << Handler.str();
  EXPECT_EQ(Handler.count("return 0x140003B0D;"), 1u) << Handler.str();
  // The optimizer may split the normal return into an early return for a
  // normal invocation and a fallthrough after the abnormal invocation.
  if (Handler.count("return 0;") == 2) {
    EXPECT_TRUE(holdsInOrder(
        Handler,
        {"if ((uint8_t)(arg0) == (uint8_t)(0)) {\n        return 0;",
         " == 3) {", " = 6;", "return 0x140003B0D;", " += 1;", "return 0;"}));
  } else {
    EXPECT_EQ(Handler.count("return 0;"), 1u) << Handler.str();
    EXPECT_TRUE(holdsInOrder(Handler, {"return 0x140003B0D;", "return 0;"}));
  }
  // The parent goes on there as the runtime resumes it, with RAX 0, which it
  // returns.
  const std::string Parent = functionIn(Source, "140003A60").str();
  std::smatch Call, Jump;
  ASSERT_TRUE(std::regex_search(Parent, Call,
                                std::regex(R"((v\d+) = sub_1400073C4\(1, )")))
      << Parent;
  const std::string Rest = Call.suffix();
  ASSERT_TRUE(std::regex_search(Rest, Jump, std::regex(R"(goto (L_bb_\d+);)")))
      << Parent;
  const std::string Clause = "} __finally {\n                if "
                             "(!neverd_seh_normal) {\n                    " +
                             Call.str();
  const std::string Test =
      "if (((uint64_t)(" + Call.str(1) + ") == 0x140003B0D)) {";
  const std::string Goto = Jump.str(), Label = "\n" + Jump.str(1) + ":\n";
  EXPECT_TRUE(holdsInOrder(Parent, {Clause, Test, Goto, "} __finally {",
                                    "sub_140007418(1, ", Label}));
  const std::string Resumed =
      StringRef(Parent).split(Label).second.split("\n    goto ").first.str();
  EXPECT_TRUE(std::regex_search(Resumed, std::regex(R"(\n    RAX\w+ = 0;)")))
      << Resumed;
}

// clang-cl ends a scope one byte past the return address of its last call,
// which is where the next one begins.
TEST(WindowsEHModesCorpus, LLVMCSeparatesScopesThatShareAQuietByte) {
  for (StringRef Architecture : {"x86_64", "aarch64"}) {
    SCOPED_TRACE(Architecture.str());
    const bool X64 = Architecture == "x86_64";
    const std::string Text = sourceOf({"seh_probe", "clang-cl", Architecture,
                                       X64 ? "fh3" : "native", true, "o2"},
                                      /*LLVMC=*/true);
    const StringRef Source(Text);
    EXPECT_FALSE(Source.contains("neverd.seh: not lowered"));
    // Several pieces of the same scope may now share one handler.
    // In the wrapped probe the inner finally covers the raise. Its normal
    // call belongs to the outer filter alone, despite the shared byte.
    const auto Wrapped = functionIn(Source, X64 ? "1400010B0" : "1400010CC");
    EXPECT_EQ(Wrapped.count("__try {"), 2u) << Wrapped.str();
    EXPECT_TRUE(holdsInOrder(
        Wrapped,
        {"    __try {\n", "        __try {\n", "            RaiseException(",
         "        } __finally {\n", "if (AbnormalTermination()) {",
         X64 ? "sub_140001130(1, " : "sub_140001170(1, ",
         X64 ? "\n        }\n        sub_1400011E0(0, "
             : "\n        }\n        sub_140001220(0, ",
         "    } __except (", "GetExceptionInformation()"}));
  }
}

// An O2 build makes the handler it registers one `jmp [pointer]`, whose
// address is all that names it.
TEST(WindowsEHModesCorpus, ARegisteredForwarderIsAFunction) {
  for (bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC);
    const std::string Source =
        sourceOf({"xframe_eh_exe", "msvc", "x86_64", "fh4", true, "o2"}, LLVMC);
    EXPECT_TRUE(functionIn(Source, "140001670").contains("return ("));
  }
}

// The ARM64 runtime calls a termination handler with the registers of the
// code it unwinds and, in X1, that frame's frame pointer.  A handler nested
// in another handler is called for the outer handler's frame, whose pointer
// is the one the outer handler took (`mov x29, x1`), or with the X19 the
// outer handler inherited, which a guarded parent keeps 0x1F0 bytes below
// it.  Both views give the nested handler that frame, and LLVM C never the
// frame of the compiler that builds its C.
TEST(WindowsEHModesCorpus, Arm64NestedHandlersTakeTheFrameTheirParentTook) {
  struct Nesting {
    bool Guarded;
    StringRef Outer, Nested, Passed, Read;
  };
  for (const Nesting &N :
       {Nesting{false, "14000B610", "14000B65C", "(void*)(uintptr_t)(arg1)",
                "*(int8_t *)(arg1 + 0x37) = 1;"},
        Nesting{true, "14000B848", "14000B890", "(arg1 - 0x1F0)",
                "*(int8_t *)((uintptr_t)((arg1 - 0x1F0)) + 0x27) = 1;"}}) {
    SCOPED_TRACE(N.Outer.str());
    const ArtifactSelector Image{"xcpt4",  "msvc",    "aarch64",
                                 "native", N.Guarded, "o0"};
    const std::string LLVMC = sourceOf(Image, /*LLVMC=*/true);
    const StringRef Lowered = functionIn(LLVMC, N.Outer);
    EXPECT_TRUE(Lowered.contains("__try {")) << Lowered.str();
    const std::string Call = ("sub_" + N.Nested + "(1, ").str();
    EXPECT_EQ(Lowered.count(Call), 1u) << Lowered.str();
    if (N.Guarded && !Lowered.contains((Call + N.Passed + ");").str())) {
      // The same pointer can also feed the volatile access in the try.
      const auto Definition = Lowered.split(" = arg1 - 0x1F0;").first;
      ASSERT_NE(Definition.size(), Lowered.size()) << Lowered.str();
      const StringRef Frame = Definition.rsplit('\n').second.trim();
      ASSERT_FALSE(Frame.empty());
      EXPECT_EQ(Lowered.count((Frame + " = ").str()), 1u);
      EXPECT_TRUE(holdsInOrder(Lowered,
                               {(Frame + " = arg1 - 0x1F0;").str(), "__try {",
                                "} __finally {", "if (AbnormalTermination()) {",
                                (Call + Frame + ");").str()}));
    } else {
      EXPECT_TRUE(Lowered.contains((Call + N.Passed + ");").str()))
          << Lowered.str();
    }
    EXPECT_FALSE(Lowered.contains("llvm_localaddress")) << Lowered.str();
    EXPECT_FALSE(Lowered.contains("neverd.seh: not lowered")) << Lowered.str();
    EXPECT_FALSE(StringRef(LLVMC).contains("neverd.seh: not lowered"));

    const std::string HighC = sourceOf(Image, /*LLVMC=*/false);
    const StringRef Filled = functionIn(HighC, N.Outer);
    EXPECT_TRUE(holdsInOrder(
        Filled, {"__try {", "} __finally {",
                 ("/* finally handler @ 0x" + N.Nested + " */").str(),
                 "if (AbnormalTermination()) {", N.Read.str()}))
        << Filled.str();
    EXPECT_FALSE(Filled.contains("#error")) << Filled.str();
  }
}

} // namespace
