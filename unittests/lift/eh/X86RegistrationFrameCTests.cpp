//===- X86RegistrationFrameCTests.cpp - Native PE32 frames as LLVM C ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The native x86 registration lowering brackets each try level with
/// `llvm.seh.scope.begin` and `llvm.seh.scope.end` and outlines filters and
/// termination handlers as callbacks that reach their parent's storage by
/// frame recovery. LLVM C prints such a frame as `__try` statements whose
/// `__except` calls the filter with GetExceptionInformation() and pointers to
/// the parent storage it reads, and whose termination handler is a helper
/// passed its flag and the same pointers (projectX86RegistrationFrames). A
/// frame of any other shape is refused whole, with why.
///
//===----------------------------------------------------------------------===//

#include "PrintedTries.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace neverd;

constexpr const char *Prelude = R"ir(
target datalayout = "e-m:x-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:32-n8:16:32-a:0:32-S32"
target triple = "i686-pc-windows-msvc"
declare void @work(i32)
declare i32 @_except_handler3(...)
declare void @llvm.seh.scope.begin()
declare void @llvm.seh.scope.end()
declare ptr @llvm.frameaddress.p0(i32 immarg)
declare ptr @llvm.eh.recoverfp(ptr, ptr)
declare ptr @llvm.localrecover(ptr, ptr, i32 immarg)
declare ptr @llvm.localaddress()
declare void @llvm.localescape(...)
)ir";

/// A `__try`/`__finally` around a `__try`/`__except`, as the native lowering
/// writes it: the filter stores the exception pointers into the parent's
/// frame at the cell \p Cell bytes below its runtime frame, and the
/// termination handler counts in the parent's storage.
std::string frame(int Cell) {
  return R"ir(
define i32 @frame(i32 %arg) personality ptr @_except_handler3 {
entry:
  %count = alloca i32, align 4
  %frame = alloca [32 x i8], align 4
  store i32 %arg, ptr %count, align 4
  call void (...) @llvm.localescape(ptr %count, ptr %frame)
  call void @llvm.seh.scope.end()
  br label %outer.enter
outer.enter:
  invoke void @llvm.seh.scope.begin() to label %outer.body unwind label %finally.pad
outer.body:
  call void @work(i32 1)
  invoke void @llvm.seh.scope.end() to label %inner.enter unwind label %finally.pad
inner.enter:
  invoke void @llvm.seh.scope.begin() to label %inner.body unwind label %except.dispatch
inner.body:
  call void @work(i32 2)
  invoke void @llvm.seh.scope.end() to label %tail.enter unwind label %except.dispatch
handler:
  call void @work(i32 3)
  br label %tail.enter
tail.enter:
  invoke void @llvm.seh.scope.begin() to label %tail.body unwind label %finally.pad
tail.body:
  call void @work(i32 4)
  invoke void @llvm.seh.scope.end() to label %done unwind label %finally.pad
done:
  call void @llvm.seh.scope.end()
  %normal.frame = call ptr @llvm.localaddress()
  call void @frame.registration.callback.0(i8 0, ptr %normal.frame)
  %result = load i32, ptr %count, align 4
  ret i32 %result
finally.pad:
  %cleanup = cleanuppad within none []
  %unwind.frame = call ptr @llvm.localaddress()
  call void @frame.registration.callback.0(i8 1, ptr %unwind.frame) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
except.dispatch:
  %switch = catchswitch within none [label %except.pad] unwind label %finally.pad
except.pad:
  %catch = catchpad within %switch [ptr @frame.registration.callback.1]
  catchret from %catch to label %handler
}

define internal void @frame.registration.callback.0(i8 zeroext %abnormal, ptr %parent.frame) {
recover.frame:
  %count.recovered = call ptr @llvm.localrecover(ptr @frame, ptr %parent.frame, i32 0)
  %flag = zext i8 %abnormal to i32
  %old = load i32, ptr %count.recovered, align 4
  %new = add i32 %old, %flag
  store i32 %new, ptr %count.recovered, align 4
  ret void
}

define internal i32 @frame.registration.callback.1() {
recover.frame:
  %registration.frame = call ptr @llvm.frameaddress.p0(i32 1)
  %parent.frame = call ptr @llvm.eh.recoverfp(ptr @frame, ptr %registration.frame)
  %frame.recovered = call ptr @llvm.localrecover(ptr @frame, ptr %parent.frame, i32 1)
  %runtime.exception.cell = getelementptr i8, ptr %registration.frame, i32 )ir" +
         std::to_string(Cell) + R"ir(
  %exception.pointers = load ptr, ptr %runtime.exception.cell, align 4
  %source.exception.cell = getelementptr inbounds i8, ptr %frame.recovered, i32 12
  store ptr %exception.pointers, ptr %source.exception.cell, align 1
  ret i32 1
}
)ir";
}

struct Printed {
  std::string Source;
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
};

/// The LLVM C of \p Body as a whole unit that names what it leaves out.
Printed print(const std::string &Body) {
  Printed Result;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(std::string(Prelude) + Body,
                                          Diagnostic, Context);
  if (!Module) {
    ADD_FAILURE() << Diagnostic.getMessage().str() << " at line "
                  << Diagnostic.getLineNo();
    return Result;
  }
  std::string Verification;
  llvm::raw_string_ostream VerificationOS(Verification);
  if (llvm::verifyModule(*Module, &VerificationOS)) {
    ADD_FAILURE() << Verification;
    return Result;
  }
  llvm::raw_string_ostream OS(Result.Source);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.TheArch = Arch::X86;
  Options.Format = BinaryFormat::COFF;
  Options.RefusedDefinitions = &Result.Refused;
  EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  OS.flush();
  return Result;
}

/// The definition of \p Name in \p Source, from its name to its closing
/// brace, or nothing: a line of the unit's own, not a statement, that names
/// it and opens a body.
std::string definition(llvm::StringRef Source, llvm::StringRef Name) {
  for (size_t At = Source.find((Name + "(").str()); At != llvm::StringRef::npos;
       At = Source.find((Name + "(").str(), At + 1)) {
    const size_t Start = Source.rfind('\n', At) + 1;
    const size_t Line = Source.find('\n', At);
    if (Line == llvm::StringRef::npos || Source[Line - 1] != '{' ||
        Source[Start] == ' ' || (At != Start && Source[At - 1] != ' '))
      continue;
    const size_t End = Source.find("\n}\n", At);
    return Source.substr(At, End == llvm::StringRef::npos ? End : End + 3 - At)
        .str();
  }
  return {};
}

TEST(X86RegistrationFrameC, NativeFramePrintsTriesAndCapturedCallbacks) {
  const Printed Unit = print(frame(-20));
  EXPECT_TRUE(Unit.Refused.empty())
      << Unit.Refused.front().Name << ": " << Unit.Refused.front().Reason;
  const std::string Parent = definition(Unit.Source, "frame");
  ASSERT_FALSE(Parent.empty()) << Unit.Source;
  // The scopes are tries: no marker, frame address or recovery is left.
  EXPECT_NE(Parent.find("__try"), std::string::npos) << Parent;
  EXPECT_NE(Parent.find("__finally"), std::string::npos) << Parent;
  EXPECT_EQ(Unit.Source.find("seh_scope"), std::string::npos) << Unit.Source;
  EXPECT_EQ(Unit.Source.find("localrecover"), std::string::npos) << Unit.Source;
  EXPECT_EQ(Unit.Source.find("recoverfp"), std::string::npos) << Unit.Source;
  EXPECT_EQ(Unit.Source.find("localaddress"), std::string::npos) << Unit.Source;
  EXPECT_EQ(Unit.Source.find("__builtin_frame_address(1)"), std::string::npos)
      << Unit.Source;

  // The filter runs in the __except expression with the exception pointers
  // and the parent's frame object.
  const size_t Except = Parent.find("__except (");
  ASSERT_NE(Except, std::string::npos) << Parent;
  const std::string Filter =
      Parent.substr(Except, Parent.find('\n', Except) - Except);
  EXPECT_NE(Filter.find("frame_registration_callback_1("), std::string::npos)
      << Filter;
  EXPECT_NE(Filter.find("GetExceptionInformation()"), std::string::npos)
      << Filter;
  EXPECT_NE(Filter.find("frame"), Filter.rfind("frame")) << Filter;

  // The termination handler is called on each path with its flag and the
  // parent's counter, never with a frame.
  EXPECT_NE(Parent.find("frame_registration_callback_0(0, "), std::string::npos)
      << Parent;
  EXPECT_NE(Parent.find("frame_registration_callback_0(1, "), std::string::npos)
      << Parent;

  // Each callback is a helper of the unit taking what it reads.
  const std::string Finally =
      definition(Unit.Source, "frame_registration_callback_0");
  ASSERT_FALSE(Finally.empty()) << Unit.Source;
  EXPECT_NE(Unit.Source.find("static void frame_registration_callback_0("),
            std::string::npos)
      << Unit.Source;
  EXPECT_NE(Finally.find("abnormal"), std::string::npos) << Finally;
  const std::string Captured =
      definition(Unit.Source, "frame_registration_callback_1");
  ASSERT_FALSE(Captured.empty()) << Unit.Source;
  EXPECT_NE(Unit.Source.find("static uint32_t frame_registration_callback_1("),
            std::string::npos)
      << Unit.Source;
  EXPECT_NE(Captured.find("exception_pointers"), std::string::npos) << Captured;
}

TEST(X86RegistrationFrameC, OtherFilterFrameReadRefusesTheWholeFrame) {
  // A word other than the exception pointers' cell is no value C can name in
  // a filter: the frame and both callbacks are left out, with why.
  const Printed Unit = print(frame(-24));
  ASSERT_EQ(Unit.Refused.size(), 3u) << Unit.Source;
  for (const auto &Definition : Unit.Refused) {
    EXPECT_NE(Definition.Reason.find("x86 registration frame has no C form: "
                                     "a registration filter reads its runtime "
                                     "frame other than at the exception "
                                     "pointers"),
              std::string::npos)
        << Definition.Name << ": " << Definition.Reason;
  }
  EXPECT_EQ(definition(Unit.Source, "frame"), "") << Unit.Source;
  EXPECT_EQ(Unit.Source.find("localrecover"), std::string::npos) << Unit.Source;
}

TEST(X86RegistrationFrameC, BlockOfEitherLevelGetsOneCopyPerTry) {
  // The native lowering enters one block through the begin marker of the
  // level the frame holds, and leaves it through that level's end marker.
  const Printed Unit = print(R"ir(
define i32 @levels(i32 %arg) personality ptr @_except_handler3 {
entry:
  %frame = alloca [32 x i8], align 4
  %level.cell = getelementptr inbounds i8, ptr %frame, i32 24
  store volatile i32 %arg, ptr %level.cell, align 4
  call void @llvm.seh.scope.end()
  %level = load volatile i32, ptr %level.cell, align 4
  switch i32 %level, label %invalid [
    i32 0, label %enter.0
    i32 1, label %enter.1
  ]
enter.0:
  invoke void @llvm.seh.scope.begin() to label %body unwind label %finally.pad
enter.1:
  invoke void @llvm.seh.scope.begin() to label %body unwind label %except.dispatch
body:
  store volatile i32 0, ptr %level.cell, align 4
  call void @work(i32 7)
  switch i32 %level, label %invalid [
    i32 0, label %leave.0
    i32 1, label %leave.1
  ]
leave.0:
  invoke void @llvm.seh.scope.end() to label %done unwind label %finally.pad
leave.1:
  invoke void @llvm.seh.scope.end() to label %done unwind label %except.dispatch
handler:
  br label %done
done:
  call void @llvm.seh.scope.end()
  ret i32 0
invalid:
  unreachable
finally.pad:
  %cleanup = cleanuppad within none []
  call void @work(i32 8) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
except.dispatch:
  %switch = catchswitch within none [label %except.pad] unwind label %finally.pad
except.pad:
  %catch = catchpad within %switch [ptr null]
  catchret from %catch to label %handler
}
)ir");
  EXPECT_TRUE(Unit.Refused.empty())
      << Unit.Refused.front().Name << ": " << Unit.Refused.front().Reason;
  const std::string Function = definition(Unit.Source, "levels");
  ASSERT_FALSE(Function.empty()) << Unit.Source;
  EXPECT_EQ(Function.find("not lowered"), std::string::npos) << Function;
  EXPECT_NE(Function.find("__finally"), std::string::npos) << Function;
  EXPECT_NE(Function.find("__except"), std::string::npos) << Function;
  // Each level's copy calls the body's work once, under its own try.
  size_t Calls = 0;
  for (size_t At = Function.find("work(7)"); At != std::string::npos;
       At = Function.find("work(7)", At + 1))
    ++Calls;
  EXPECT_EQ(Calls, 2u) << Function;
  EXPECT_EQ(Unit.Source.find("seh_scope"), std::string::npos) << Unit.Source;
}

/// The xcpt4 image of the cookie profile \p Cookie (gs or no-gs) and the
/// optimization \p Level (o0 or o2), or nothing when the corpus is absent.
std::optional<BinaryImage> xcpt4(llvm::StringRef Cookie,
                                 llvm::StringRef Level) {
  if (NEVERD_BINARY_CORPUS_ROOT[0] == '\0')
    return std::nullopt;
  const auto Path =
      std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
      "corpus/windows-eh/msvc/x86/native" / Cookie.str() / Level.str() /
      "windows-seh-tests" /
      ("xcpt4-msvc-x86-native-" + Cookie.str() + "-" + Level.str() + ".exe");
  if (!std::filesystem::exists(Path))
    return std::nullopt;
  auto Image = loadBinary(Path.string());
  if (!Image) {
    ADD_FAILURE() << llvm::toString(Image.takeError());
    return std::nullopt;
  }
  return std::move(*Image);
}

/// The machine-faithful source lift of \p Entry alone, as LLVM C prints it.
PipelineResult sourceLift(const BinaryImage &Image, va_t Entry,
                          llvm::LLVMContext &Context,
                          std::set<va_t> AnalysisView = {}) {
  PipelineOptions Options;
  Options.EmitDumpOutput = false;
  Options.SourceProjection = Options.LiftMode = true;
  Options.OmitRefusedLLVMBodies = true;
  Options.OnlyFunctionEntries.insert(Entry);
  Options.AnalysisViewEntries = std::move(AnalysisView);
  return Pipeline().run(Image, Context, Options);
}

Printed printModule(llvm::Module &Module, const BinaryImage &Image) {
  Printed Result;
  llvm::raw_string_ostream OS(Result.Source);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.RefusedDefinitions = &Result.Refused;
  EXPECT_TRUE(LLVMCEmitter().emit(Module, OS, Options, nullptr, &Image));
  OS.flush();
  return Result;
}

TEST(X86RegistrationFrameC, CorpusNativeFramePrintsItsTries) {
  // xcpt4's /Od function at 0x405A80: a __try/__except inside a
  // __try/__finally, lowered natively when selected.
  const auto Image = xcpt4("no-gs", "o0");
  if (!Image)
    GTEST_SKIP() << "the windows-eh corpus is not configured";
  llvm::LLVMContext Context;
  const auto Result = sourceLift(*Image, 0x405A80, Context);
  ASSERT_TRUE(Result.Success) << Result.Error;
  EXPECT_EQ(Result.NativeSEHSelections, std::set<va_t>{0x405A80});
  EXPECT_TRUE(unloweredNativeSEHSelections(Result).empty());
  const Printed Unit = printModule(*Result.LlvmModule, *Image);
  for (const auto &Definition : Unit.Refused)
    ADD_FAILURE() << Definition.Name << ": " << Definition.Reason;
  EXPECT_NE(Unit.Source.find("__finally"), std::string::npos) << Unit.Source;
  EXPECT_NE(Unit.Source.find("GetExceptionInformation()"), std::string::npos)
      << Unit.Source;
  EXPECT_EQ(Unit.Source.find("seh_scope"), std::string::npos) << Unit.Source;
  EXPECT_EQ(Unit.Source.find("not lowered"), std::string::npos) << Unit.Source;
}

TEST(X86RegistrationFrameC, CorpusUnloweredSelectionReadsItsAnalysisView) {
  // xcpt4's /O2 /GS function at 0x405050 keeps an EH4 frame whose native
  // lowering does not take: the machine attempt leaves its C without a
  // __try, and its analysis view prints the scopes.
  const auto Image = xcpt4("gs", "o2");
  if (!Image)
    GTEST_SKIP() << "the windows-eh corpus is not configured";
  llvm::LLVMContext Context;
  const auto Attempt = sourceLift(*Image, 0x405050, Context);
  ASSERT_TRUE(Attempt.Success) << Attempt.Error;
  EXPECT_EQ(Attempt.NativeSEHSelections, std::set<va_t>{0x405050});
  const auto Unlowered = unloweredNativeSEHSelections(Attempt);
  EXPECT_EQ(Unlowered, std::set<va_t>{0x405050});
  const auto View = sourceLift(*Image, 0x405050, Context, Unlowered);
  ASSERT_TRUE(View.Success) << View.Error;
  EXPECT_TRUE(View.NativeSEHSelections.empty());
  const Printed Unit = printModule(*View.LlvmModule, *Image);
  EXPECT_NE(Unit.Source.find("__try"), std::string::npos) << Unit.Source;
  EXPECT_EQ(Unit.Source.find("not lowered"), std::string::npos) << Unit.Source;
}

/// The definition of the function that \p Signature opens in \p Source.
std::string definition(const std::string &Source, llvm::StringRef Signature) {
  const size_t Start = Source.find(Signature.str() + " {");
  if (Start == std::string::npos)
    return {};
  const size_t End = Source.find("\n}\n", Start);
  return Source.substr(Start, End == std::string::npos ? End : End + 3 - Start);
}

/// The text from \p Opening to the brace that closes the block it opens.
llvm::StringRef braced(llvm::StringRef Text, llvm::StringRef Opening) {
  const size_t At = Text.find(Opening);
  if (At == llvm::StringRef::npos)
    return {};
  int Depth = 0;
  for (size_t I = At; I < Text.size(); ++I) {
    if (Text[I] == '{')
      ++Depth;
    else if (Text[I] == '}' && --Depth == 0)
      return Text.slice(At, I + 1);
  }
  return {};
}

TEST(X86RegistrationFrameC, CorpusAnalysisViewReturnsFromAFinally) {
  // xcpt4's /Od function at 0x404840: a __try/__finally whose __finally
  // returns when the flag its try sets and clears is still set, inside a
  // __try/__finally inside a __try/__except. MSVC compiles the return to a
  // local unwind, which runs the outer __finally, and a jump to the
  // epilogue. Before, the view printed no __try: the lowering refused the
  // jump out of the __finally, and the local unwind ended its block, so it
  // ran no __finally either.
  const auto Image = xcpt4("no-gs", "o0");
  if (!Image)
    GTEST_SKIP() << "the windows-eh corpus is not configured";
  llvm::LLVMContext Context;
  const auto View = sourceLift(*Image, 0x404840, Context, {0x404840});
  ASSERT_TRUE(View.Success) << View.Error;
  const Printed Unit = printModule(*View.LlvmModule, *Image);
  const std::string Function =
      definition(Unit.Source, "void sub_404840(uint32_t arg0, uint32_t arg1)");
  ASSERT_FALSE(Function.empty()) << Unit.Source;
  EXPECT_EQ(Function.find("not lowered"), std::string::npos) << Function;
  EXPECT_EQ(printed_tries::jumpIntoATry(Function), "") << Function;
  // The try sets the flag, counts, and clears it: a fault in the count
  // leaves it set for the __finally, which reads it.
  const size_t Inner = Function.find("} __finally {");
  ASSERT_NE(Inner, std::string::npos) << Function;
  const llvm::StringRef Try = llvm::StringRef(Function).take_front(Inner);
  EXPECT_NE(Try.find("var_m24 = 1;"), llvm::StringRef::npos) << Function;
  EXPECT_NE(Try.find("var_m24 = 0;"), llvm::StringRef::npos) << Function;
  const llvm::StringRef Clause =
      braced(llvm::StringRef(Function).drop_front(Inner), "__finally {");
  ASSERT_FALSE(Clause.empty()) << Function;
  EXPECT_NE(Clause.find("var_m24"), llvm::StringRef::npos) << Function;
  // Its return leaves the outer __finally's try, whose termination code the
  // local unwind runs as a copy of its own.
  const size_t Jump = Clause.find("goto L_");
  ASSERT_NE(Jump, llvm::StringRef::npos) << Function;
  EXPECT_NE(Clause.take_front(Jump).rfind("neverd_seh_normal = 1;"),
            llvm::StringRef::npos)
      << Function;
  size_t Tests = 0;
  for (size_t At = Function.find("== 6)"); At != std::string::npos;
       At = Function.find("== 6)", At + 1))
    ++Tests;
  EXPECT_EQ(Tests, 3u) << Function;
}

TEST(X86RegistrationFrameC, CorpusAnalysisViewFinallyThatAlwaysReturns) {
  // xcpt4's /Od function at 0x401490: a __try/__finally whose __finally
  // counts and returns, inside a __try/__finally. Its funclet only jumps
  // out, so no unwind edge places it: its range does. Before, the view
  // printed no __try.
  const auto Image = xcpt4("no-gs", "o0");
  if (!Image)
    GTEST_SKIP() << "the windows-eh corpus is not configured";
  llvm::LLVMContext Context;
  const auto View = sourceLift(*Image, 0x401490, Context, {0x401490});
  ASSERT_TRUE(View.Success) << View.Error;
  const Printed Unit = printModule(*View.LlvmModule, *Image);
  const std::string Function =
      definition(Unit.Source, "void sub_401490(uint32_t arg0)");
  ASSERT_FALSE(Function.empty()) << Unit.Source;
  EXPECT_EQ(Function.find("not lowered"), std::string::npos) << Function;
  EXPECT_EQ(printed_tries::jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Outer = braced(Function, "__try {");
  ASSERT_FALSE(Outer.empty()) << Function;
  const llvm::StringRef Clause = braced(Outer, "__finally {");
  ASSERT_FALSE(Clause.empty()) << Function;
  const size_t Jump = Clause.find("goto L_");
  ASSERT_NE(Jump, llvm::StringRef::npos) << Function;
  EXPECT_NE(Clause.take_front(Jump).rfind("neverd_seh_normal = 1;"),
            llvm::StringRef::npos)
      << Function;
  EXPECT_EQ(Function.find("seh_cleanup_done"), std::string::npos) << Function;
}

TEST(X86RegistrationFrameC, CorpusAnalysisViewOptimizedFinallyCallAndExit) {
  // xcpt4's /O2 /GS function at 0x403EC0: a __try/__finally inside a
  // __try/__except whose __finally calls a function and returns when the
  // flag its try sets and clears is still set. The normal path calls the
  // body past its handler's `mov ecx, [ebp + 0xc]`, which ECX holds already,
  // and the return leaves the __except's try too, which runs nothing of it.
  // Before, the view printed no __try.
  const auto Image = xcpt4("gs", "o2");
  if (!Image)
    GTEST_SKIP() << "the windows-eh corpus is not configured";
  llvm::LLVMContext Context;
  const auto View = sourceLift(*Image, 0x403EC0, Context, {0x403EC0});
  ASSERT_TRUE(View.Success) << View.Error;
  const Printed Unit = printModule(*View.LlvmModule, *Image);
  // The definition: the line naming the function that opens a body.
  size_t Open = std::string::npos;
  for (size_t At = Unit.Source.find(" sub_403EC0(");
       At != std::string::npos && Open == std::string::npos;
       At = Unit.Source.find(" sub_403EC0(", At + 1)) {
    const size_t LineEnd = Unit.Source.find('\n', At);
    if (LineEnd != std::string::npos &&
        llvm::StringRef(Unit.Source).slice(At, LineEnd).ends_with(") {"))
      Open = At;
  }
  ASSERT_NE(Open, std::string::npos) << Unit.Source;
  const size_t End = Unit.Source.find("\n}\n", Open);
  const std::string Function = Unit.Source.substr(Open, End - Open + 3);
  EXPECT_EQ(Function.find("not lowered"), std::string::npos) << Function;
  EXPECT_EQ(printed_tries::jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Clause = braced(Function, "__finally {");
  ASSERT_FALSE(Clause.empty()) << Function;
  EXPECT_NE(Clause.find("goto L_"), llvm::StringRef::npos) << Function;
  EXPECT_NE(Function.find("__except ("), std::string::npos) << Function;
}

TEST(X86RegistrationFrameC, CorpusAnalysisViewTryPastADebugBreak) {
  // xframe_eh_exe's /Od function at 0x401470 starts with a check that ends
  // in `int3`, where the loader's range, and so its byte scan for try-level
  // stores, stops: the CFG builder cuts after each constant store of the
  // level itself, so each block keeps one level. Before, the stores into the
  // try and out of it shared a block with the code before them, and the view
  // printed no __try.
  if (NEVERD_BINARY_CORPUS_ROOT[0] == '\0')
    GTEST_SKIP() << "the windows-eh corpus is not configured";
  const auto Path = std::filesystem::path(NEVERD_BINARY_CORPUS_ROOT) /
                    "corpus/windows-eh/msvc/x86/native/no-gs/o0/"
                    "windows-seh-tests/xframe_eh_exe-msvc-x86-native-no-gs-"
                    "o0.exe";
  if (!std::filesystem::exists(Path))
    GTEST_SKIP() << "the windows-eh corpus is not configured";
  auto Image = loadBinary(Path.string());
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  llvm::LLVMContext Context;
  const auto View = sourceLift(*Image, 0x401470, Context, {0x401470});
  ASSERT_TRUE(View.Success) << View.Error;
  const Printed Unit = printModule(*View.LlvmModule, *Image);
  size_t Open = std::string::npos;
  for (size_t At = Unit.Source.find(" sub_401470(");
       At != std::string::npos && Open == std::string::npos;
       At = Unit.Source.find(" sub_401470(", At + 1)) {
    const size_t LineEnd = Unit.Source.find('\n', At);
    if (LineEnd != std::string::npos &&
        llvm::StringRef(Unit.Source).slice(At, LineEnd).ends_with(") {"))
      Open = At;
  }
  ASSERT_NE(Open, std::string::npos) << Unit.Source;
  const size_t End = Unit.Source.find("\n}\n", Open);
  const std::string Function = Unit.Source.substr(Open, End - Open + 3);
  EXPECT_EQ(Function.find("not lowered"), std::string::npos) << Function;
  EXPECT_NE(Function.find("__try {"), std::string::npos) << Function;
  EXPECT_NE(Function.find("__debugbreak();"), std::string::npos) << Function;
  EXPECT_EQ(printed_tries::jumpIntoATry(Function), "") << Function;
}

} // namespace
