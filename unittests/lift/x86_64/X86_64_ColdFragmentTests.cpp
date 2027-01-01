//===- X86_64_ColdFragmentTests.cpp - GCC .cold parts of a function -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// GCC's hot/cold partitioning moves a function's cleanup to `foo.cold`,
/// whose FDE begins inside the function's frame.  The fragment is the
/// function's own code, entered by a jump with its frame: a function of its
/// own reads the parent's registers as unknown values.
///
/// The fixture, test_gcc_cold_fragment_x64.s, is GCC 15.2's output for a
/// cleanup that destroys a local before _Unwind_Resume, linked with its
/// symbols and stripped.  test_gcc_frameless_cold_x64.s is GCC's isolated
/// trap part of a frameless function, whose FDE begins with the entry rule;
/// test_entry_like_parts_x64.s holds entry-like parts that stay functions.
/// test_gcc_cold_case_x64.s and test_gcc_cold_case_abs_x64.s are GCC's cold
/// part of a switch whose first case aborts. test_gcc_cold_pad_x64.s has a
/// part that begins with a landing pad.
///
//===----------------------------------------------------------------------===//

#include "../core/SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/loader/DWARF/ItaniumEH.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/raw_ostream.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

using namespace neverd;

namespace {

/// The fixture \p File, linked by ld.lld.
std::optional<BinaryImage> loadFixture(llvm::StringRef File) {
  const std::filesystem::path Path =
      std::filesystem::path(TEST_OBJ_DIR) / File.str();
  if (!std::filesystem::exists(Path))
    return std::nullopt;
  auto ImageOrErr = loadBinary(Path);
  if (!ImageOrErr) {
    ADD_FAILURE() << llvm::toString(ImageOrErr.takeError());
    return std::nullopt;
  }
  return std::move(*ImageOrErr);
}

/// The HighC source of every function of \p Img.
std::string decompileAll(const BinaryImage &Img, bool Structured = true) {
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  if (!Result.Success)
    return "pipeline failed: " + Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.StructuredExceptionSyntax = Structured;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  if (!HighCEmitter().emit(Result.HighFuncs, OS, Options))
    return "emission failed";
  return Source;
}

/// The definition of \p Name in \p Source, or empty.
std::string definitionOf(const std::string &Source, llvm::StringRef Name) {
  const std::string Head = " " + Name.str() + "(";
  size_t At = 0;
  while ((At = Source.find(Head, At)) != std::string::npos) {
    const size_t LineEnd = Source.find('\n', At);
    if (LineEnd != std::string::npos && LineEnd > 0 &&
        Source[LineEnd - 1] == '{') {
      const size_t Begin = Source.rfind('\n', At) + 1;
      return Source.substr(Begin, Source.find("\n}\n", At) - Begin);
    }
    At += Head.size();
  }
  return {};
}

/// The start of `gcc_cold_guard.cold`, which the linked copy names.
std::optional<va_t> coldStart() {
  const std::optional<BinaryImage> Named =
      loadFixture("test_gcc_cold_fragment_x64.so");
  if (!Named)
    return std::nullopt;
  const Symbol *Cold = Named->findSymbol("gcc_cold_guard.cold");
  if (!Cold)
    return std::nullopt;
  return Cold->Addr;
}

// The loader binds the fragment to the function its landing pad jumps from,
// as an x64 chained unwind record is bound to its primary.
TEST(X86_64ColdFragment, TheLoaderBindsTheColdPartToItsFunction) {
  const std::optional<BinaryImage> Img =
      loadFixture("test_gcc_cold_fragment_x64_stripped.so");
  const std::optional<va_t> Cold = coldStart();
  if (!Img || !Cold)
    GTEST_SKIP() << "the fixture links with ld.lld";
  EXPECT_TRUE(Img->ContinuationCodeStarts.count(*Cold));
  const ExceptionFunction *Fragment =
      Img->ExceptionMetadata.findFunctionEntry(*Cold);
  ASSERT_NE(Fragment, nullptr);
  EXPECT_EQ(Fragment->Kind, RuntimeFunctionKind::Fragment);
  const Symbol *Parent = Img->findSymbol("gcc_cold_guard");
  ASSERT_NE(Parent, nullptr);
  const ExceptionFunction *Primary =
      Img->ExceptionMetadata.findFunctionEntry(Parent->Addr);
  ASSERT_NE(Primary, nullptr);
  ASSERT_EQ(Primary->FragmentRanges.size(), 1u);
  EXPECT_EQ(Primary->FragmentRanges[0].Begin, *Cold);
}

// Stripped, the cold part is no function: gcc_cold_guard's landing pad runs
// its cleanup, which destroys `g` and resumes unwinding with the exception
// object.  As a function of its own, the part read RBX and RBP unknown, and
// gcc_cold_guard, whose cleanup path ended in a call of it, returned no value.
TEST(X86_64ColdFragment, AStrippedColdPartIsItsFunctionsCode) {
  const std::optional<BinaryImage> Img =
      loadFixture("test_gcc_cold_fragment_x64_stripped.so");
  const std::optional<va_t> Cold = coldStart();
  if (!Img || !Cold)
    GTEST_SKIP() << "the fixture links with ld.lld";
  const std::string Source = decompileAll(*Img);
  const std::string Parent = definitionOf(Source, "gcc_cold_guard");
  ASSERT_FALSE(Parent.empty()) << Source;
  EXPECT_EQ(Parent.rfind("void ", 0), std::string::npos) << Source;
  EXPECT_NE(Parent.find("_Unwind_Resume("), std::string::npos) << Source;
  EXPECT_EQ(Parent.find("unknown"), std::string::npos) << Source;
  EXPECT_TRUE(definitionOf(Source, "sub_" + llvm::utohexstr(*Cold)).empty())
      << Source;
}

// With its symbols, the part `gcc_cold_guard.cold` names is the function's
// code too, and no definition of its own.
TEST(X86_64ColdFragment, ANamedColdPartIsItsFunctionsCode) {
  const std::optional<BinaryImage> Img =
      loadFixture("test_gcc_cold_fragment_x64.so");
  if (!Img)
    GTEST_SKIP() << "the fixture links with ld.lld";
  const std::string Source = decompileAll(*Img);
  const std::string Parent = definitionOf(Source, "gcc_cold_guard");
  ASSERT_FALSE(Parent.empty()) << Source;
  EXPECT_NE(Parent.find("_Unwind_Resume("), std::string::npos) << Source;
  EXPECT_EQ(Parent.find("unknown"), std::string::npos) << Source;
  EXPECT_TRUE(definitionOf(Source, "gcc_cold_guard_cold").empty()) << Source;
  // The function list holds no function the name begins.
  const Symbol *Cold = Img->findSymbol("gcc_cold_guard.cold");
  ASSERT_NE(Cold, nullptr);
  EXPECT_TRUE(llvm::none_of(Img->getFunctionSymbols(), [&](const Symbol *Sym) {
    return Sym->Addr == Cold->Addr;
  }));
}

/// The address of \p Name in the linked fixture \p File, which keeps its
/// symbols.
std::optional<va_t> symbolStart(llvm::StringRef File, llvm::StringRef Name) {
  const std::optional<BinaryImage> Named = loadFixture(File);
  if (!Named)
    return std::nullopt;
  const Symbol *Sym = Named->findSymbol(Name);
  if (!Sym)
    return std::nullopt;
  return Sym->Addr;
}

/// Whether \p Img binds the part at \p Start to the function at \p Parent.
bool boundTo(const BinaryImage &Img, va_t Start, va_t Parent) {
  const ExceptionFunction *Part =
      Img.ExceptionMetadata.findFunctionEntry(Start);
  const ExceptionFunction *Primary =
      Img.ExceptionMetadata.findFunctionEntry(Parent);
  return Part && Primary && Part->Kind == RuntimeFunctionKind::Fragment &&
         Img.ContinuationCodeStarts.count(Start) &&
         llvm::any_of(Primary->FragmentRanges,
                      [&](const ExceptionAddressRange &Range) {
                        return Range.Begin == Start;
                      });
}

// A part that begins with a landing pad begins with a `nop`, and the rules of
// its frame take effect after that.  Read at its first byte they are the entry
// rule's, and the part was a function whose handler the hot part never reached:
// an exception out of the handler passed the function's guard by.
TEST(X86_64ColdFragment, TheLoaderBindsAPartThatBeginsWithALandingPad) {
  const std::optional<BinaryImage> Img =
      loadFixture("test_gcc_cold_pad_x64_stripped.so");
  const std::optional<va_t> Cold =
      symbolStart("test_gcc_cold_pad_x64.so", "gcc_cold_pad.cold");
  if (!Img || !Cold)
    GTEST_SKIP() << "the fixture links with ld.lld";
  const Symbol *Parent = Img->findSymbol("gcc_cold_pad");
  ASSERT_NE(Parent, nullptr);
  EXPECT_TRUE(boundTo(*Img, *Cold, Parent->Addr));
  const ExceptionFunction *Primary =
      Img->ExceptionMetadata.findFunctionEntry(Parent->Addr);
  ASSERT_NE(Primary, nullptr);
  ASSERT_TRUE(Primary->Itanium);
  // The function's table has the row of the handler's end, whose pad follows
  // the `nop`.
  EXPECT_TRUE(llvm::any_of(Primary->Itanium->CallSites,
                           [&](const ItaniumCallSite &Site) {
                             return Site.GuardedRange.Begin > *Cold &&
                                    Site.LandingPadVA == *Cold + 1;
                           }));
}

// The first call of step passes the incoming argument unchanged. The
// other two set it before their exception-table rows. Selecting only the
// caller leaves the PLT's indirect jumps out of argument recovery.
TEST(X86_64ColdFragment, SelectingOnlyTheCallerKeepsTheIncomingArgument) {
  for (const char *File :
       {"test_gcc_cold_pad_x64.so", "test_gcc_cold_pad_x64_stripped.so"}) {
    SCOPED_TRACE(File);
    const auto Img = loadFixture(File);
    if (!Img)
      GTEST_SKIP() << "the fixture links with ld.lld";
    const Symbol *Caller = Img->findSymbol("gcc_cold_pad");
    ASSERT_NE(Caller, nullptr);
    llvm::LLVMContext Ctx;
    PipelineOptions Opts;
    Opts.EmitDumpOutput = false;
    Opts.OnlyFunctionEntries.insert(Caller->Addr);
    Pipeline P;
    PipelineResult Result = P.run(*Img, Ctx, Opts);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto Source = [&]() {
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      Pipeline::dumpHighIR(Result.HighFuncs, OS);
      return Text;
    };
    const std::string Original = Source();
    const size_t First = Original.find("step(");
    ASSERT_NE(First, std::string::npos) << Original;
    EXPECT_EQ(Original.find("step(arg0)"), First) << Original;
    EXPECT_EQ(Original.find("step()"), std::string::npos) << Original;

    // Direct the two explicit setups to another import. The untouched
    // parameter alone cannot establish that step reads it.
    std::vector<MedOp *> Steps;
    std::optional<MedVar> Other;
    for (auto &Block : Result.MedFuncs.front().Blocks)
      for (auto &Op : Block.Ops) {
        if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
          continue;
        const Import *Target = Img->findImportStubAt(Op.Inputs[0].ConstVal);
        if (Target && Target->Name == "step")
          Steps.push_back(&Op);
        if (Target && Target->Name == "leave")
          Other = Op.Inputs[0];
      }
    ASSERT_EQ(Steps.size(), 3u);
    ASSERT_TRUE(Other);
    for (MedOp *Call : llvm::drop_begin(Steps))
      Call->Inputs[0] = *Other;
    P.rebuildHighIR(*Img, Opts, Result);
    const std::string Unrelated = Source();
    EXPECT_NE(Unrelated.find("step()"), std::string::npos) << Unrelated;
  }
}

// Its handler and its cleanup are the function's code.
TEST(X86_64ColdFragment, APartThatBeginsWithALandingPadIsItsFunctionsCode) {
  const std::optional<BinaryImage> Img =
      loadFixture("test_gcc_cold_pad_x64_stripped.so");
  const std::optional<va_t> Cold =
      symbolStart("test_gcc_cold_pad_x64.so", "gcc_cold_pad.cold");
  if (!Img || !Cold)
    GTEST_SKIP() << "the fixture links with ld.lld";
  {
    SCOPED_TRACE("unstructured");
    const std::string Source = decompileAll(*Img, false);
    const std::string Parent = definitionOf(Source, "gcc_cold_pad");
    ASSERT_FALSE(Parent.empty()) << Source;
    EXPECT_NE(Parent.find("__cxa_begin_catch("), std::string::npos) << Source;
    EXPECT_NE(Parent.find("__cxa_end_catch("), std::string::npos) << Source;
    EXPECT_NE(Parent.find("_Unwind_Resume("), std::string::npos) << Source;
    EXPECT_EQ(Parent.find("unknown"), std::string::npos) << Source;
    EXPECT_TRUE(definitionOf(Source, "sub_" + llvm::utohexstr(*Cold)).empty())
        << Source;
  }
  const std::string Source = decompileAll(*Img);
  const std::string Parent = definitionOf(Source, "gcc_cold_pad");
  ASSERT_FALSE(Parent.empty()) << Source;
  EXPECT_NE(Parent.find("catch (...)"), std::string::npos) << Source;
  EXPECT_NE(Parent.find("throw;"), std::string::npos) << Source;
  EXPECT_EQ(Parent.find("__cxa_begin_catch("), std::string::npos) << Source;
  EXPECT_EQ(Parent.find("__cxa_end_catch("), std::string::npos) << Source;
  EXPECT_EQ(Parent.find("_Unwind_Resume("), std::string::npos) << Source;
  EXPECT_EQ(Parent.find("unknown"), std::string::npos) << Source;
  EXPECT_TRUE(definitionOf(Source, "sub_" + llvm::utohexstr(*Cold)).empty())
      << Source;

  // Steps 1, 2 and 3 record themselves. Leaving the catch destroys the
  // exception (4) before the guard leaves (5), even if step 3 throws.
  const std::string Oracle = R"(
static unsigned Mode, Steps, Trace;
static void record(unsigned Value) { Trace = Trace * 10 + Value; }

struct Caught {
  ~Caught() { record(4); }
};

int64_t step(...) {
  record(++Steps);
  if (Steps == 1 && Mode == 1) throw 101;
  if (Steps == 2 && Mode >= 2) throw Caught{};
  if (Steps == 3 && Mode == 3) throw 103;
  return 8 + Steps;
}
int64_t leave(...) { record(5); return 0; }

int main() {
  for (Mode = 0; Mode != 4; ++Mode) {
    Steps = Trace = 0;
    int Result = 0, Thrown = 0;
    try { Result = gcc_cold_pad(125); }
    catch (int X) { Thrown = X; }
    if (Mode == 0 && (Trace != 125 || Result != 19 || Thrown)) return 1;
    if (Mode == 1 && (Trace != 15 || Thrown != 101)) return 2;
    if (Mode == 2 && (Trace != 12345 || Result != 2 || Thrown)) return 3;
    if (Mode == 3 && (Trace != 12345 || Thrown != 103)) return 4;
  }
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    source_call_execution_test::compileAndRun(
        "#include <stdint.h>\nextern \"C\" void _Unwind_Resume(void "
        "*);\nextern \"C\" void __cxa_end_catch();\nint64_t "
        "step(...);\nint64_t leave(...);\n" +
            Parent + "\n}\n" + Oracle,
        {"--driver-mode=g++", "-x", "c++", "-std=c++17", Level});
  }
}

// A frameless function's isolated trap part begins with the entry rule, so
// no frame shows it continuing the function.  Nothing names it a function
// (its `.cold` name is GCC's name for a part), and the function's branches
// enter it with the entry frame.
TEST(X86_64ColdFragment, TheLoaderBindsAFramelessTrapPart) {
  const std::optional<va_t> Cold =
      symbolStart("test_gcc_frameless_cold_x64.so", "frameless_cold_mark.cold");
  const std::optional<va_t> Mark =
      symbolStart("test_gcc_frameless_cold_x64.so", "frameless_cold_mark");
  if (!Cold || !Mark)
    GTEST_SKIP() << "the fixture links with ld.lld";
  for (const char *File : {"test_gcc_frameless_cold_x64.so",
                           "test_gcc_frameless_cold_x64_stripped.so"}) {
    SCOPED_TRACE(File);
    const std::optional<BinaryImage> Img = loadFixture(File);
    ASSERT_TRUE(Img);
    EXPECT_TRUE(boundTo(*Img, *Cold, *Mark));
  }
}

// Bound, the part is a case of the inlined switch: the table's unowned tags
// enter it, so the dispatch is a switch whose isolated path traps, and the
// part has no definition of its own.  As a function, the part was called,
// and the dispatch that reaches it was emitted as a call through the table.
TEST(X86_64ColdFragment, AFramelessTrapPartIsACaseOfItsSwitch) {
  const std::optional<BinaryImage> Img =
      loadFixture("test_gcc_frameless_cold_x64_stripped.so");
  const std::optional<va_t> Cold =
      symbolStart("test_gcc_frameless_cold_x64.so", "frameless_cold_mark.cold");
  if (!Img || !Cold)
    GTEST_SKIP() << "the fixture links with ld.lld";
  const std::string Source = decompileAll(*Img);
  const std::string Mark = definitionOf(Source, "frameless_cold_mark");
  ASSERT_FALSE(Mark.empty()) << Source;
  EXPECT_EQ(Mark.find("not proved"), std::string::npos) << Source;
  EXPECT_NE(Mark.find("switch ("), std::string::npos) << Source;
  EXPECT_EQ(Mark.find("(*)"), std::string::npos) << Source;
  EXPECT_NE(Mark.find("__builtin_trap()"), std::string::npos) << Source;
  EXPECT_TRUE(definitionOf(Source, "sub_" + llvm::utohexstr(*Cold)).empty())
      << Source;
}

/// The offset the first rule of \p Function puts the frame's address at.
int64_t *firstFrameOffset(ExceptionFunction &Function) {
  if (Function.Dwarf)
    for (CFIInstruction &Rule : Function.Dwarf->Instructions)
      if (Rule.Kind == CFIOpKind::DefCFAOffset)
        return &Rule.Offset;
  return nullptr;
}

// A whole case of a switch can be cold: `case 0: abort();`. No branch enters
// that part, only the switch's table, which holds each case's distance from
// it or its address. The function reads that table and jumps with the frame
// the part's rules describe, so the part is its code. As a function of its
// own the part ended the table before its first case, and the switch trapped
// on every value.
TEST(X86_64ColdFragment, APartOnlyATableEntersIsACaseOfItsSwitch) {
  for (const char *File :
       {"test_gcc_cold_case_x64.so", "test_gcc_cold_case_x64_stripped.so",
        "test_gcc_cold_case_abs_x64.elf"}) {
    SCOPED_TRACE(File);
    const char *Named = llvm::StringRef(File).contains("abs")
                            ? File
                            : "test_gcc_cold_case_x64.so";
    const std::optional<va_t> Cold = symbolStart(Named, "cold_case_pick.cold");
    const std::optional<va_t> Pick = symbolStart(Named, "cold_case_pick");
    if (!Cold || !Pick)
      GTEST_SKIP() << "the fixture links with ld.lld";
    std::optional<BinaryImage> Img = loadFixture(File);
    ASSERT_TRUE(Img);
    EXPECT_TRUE(boundTo(*Img, *Cold, *Pick));
    const std::string Source = decompileAll(*Img);
    const std::string Switch = definitionOf(Source, "cold_case_pick");
    ASSERT_FALSE(Switch.empty()) << Source;
    EXPECT_NE(Switch.find("switch ("), std::string::npos) << Source;
    EXPECT_NE(Switch.find("abort();"), std::string::npos) << Source;
    EXPECT_EQ(Switch.find("not proved"), std::string::npos) << Source;

    // With rules for another frame the part continues no code that jumps
    // through the table, and stays a function.
    ExceptionInfo &Info = Img->ExceptionMetadata;
    ExceptionFunction *Part = nullptr;
    for (ExceptionFunction &Function : Info.Functions) {
      Function.FragmentRanges.clear();
      if (Function.CodeRange.Begin == *Cold)
        Part = &Function;
    }
    ASSERT_NE(Part, nullptr);
    const auto Unbind = [&] {
      Part->Kind = RuntimeFunctionKind::Primary;
      Part->PrimaryFunctionIndex.reset();
      Img->ContinuationCodeStarts.clear();
    };
    int64_t *Offset = firstFrameOffset(*Part);
    ASSERT_NE(Offset, nullptr);
    Unbind();
    *Offset += 16;
    dwarf_eh::bindColdFragments(*Img);
    EXPECT_FALSE(boundTo(*Img, *Cold, *Pick));
    *Offset -= 16;
    dwarf_eh::bindColdFragments(*Img);
    EXPECT_TRUE(boundTo(*Img, *Cold, *Pick));
  }
}

// An entry-like part that anything names as a function stays one: a direct
// call, a return, a relocated pointer, or a name of its own.
TEST(X86_64ColdFragment, EntryLikePartsSomethingNamesStayFunctions) {
  const char *Named = "test_entry_like_parts_x64.so";
  const std::optional<va_t> Parent = symbolStart(Named, "jumps_to_parts");
  const std::optional<va_t> Bound = symbolStart(Named, "bound_trap");
  const std::optional<va_t> Called = symbolStart(Named, "called_trap");
  const std::optional<va_t> Returning = symbolStart(Named, "returning_part");
  const std::optional<va_t> Pointed = symbolStart(Named, "pointed_trap");
  const std::optional<BinaryImage> Stripped =
      loadFixture("test_entry_like_parts_x64_stripped.so");
  if (!Parent || !Bound || !Called || !Returning || !Pointed || !Stripped)
    GTEST_SKIP() << "the fixture links with ld.lld";
  EXPECT_TRUE(boundTo(*Stripped, *Bound, *Parent));
  for (va_t Part : {*Called, *Returning, *Pointed}) {
    SCOPED_TRACE(llvm::utohexstr(Part));
    const ExceptionFunction *Function =
        Stripped->ExceptionMetadata.findFunctionEntry(Part);
    ASSERT_NE(Function, nullptr);
    EXPECT_EQ(Function->Kind, RuntimeFunctionKind::Primary);
    EXPECT_FALSE(Stripped->ContinuationCodeStarts.count(Part));
  }
  // With its symbols, bound_trap's own name keeps it a function as well.
  const std::optional<BinaryImage> WithNames = loadFixture(Named);
  ASSERT_TRUE(WithNames);
  EXPECT_FALSE(WithNames->ContinuationCodeStarts.count(*Bound));
}

} // namespace
