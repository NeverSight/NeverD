//===- SEHSharedTryLayoutTests.cpp - Blocks that share a __try ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// LLVM C prints a function whose SEH ranges are fragmented block by block,
/// each block inside the `__try` of every scope it runs in.  Blocks that
/// follow one another under the same scopes share those tries as far as C
/// lets them: a jump may not enter a `__try`, so a block that code outside
/// the try jumps to opens a try of its own.
///
/// A `__finally` printed that way runs its termination code unless a flag
/// says the try was left normally.  A jump sets the flag where it leaves the
/// try of a `__finally`, and a block under one clears it where a jump may
/// reach the block with the flag set.
///
//===----------------------------------------------------------------------===//

#include "PrintedTries.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using namespace neverd;
using printed_tries::jumpIntoATry;

constexpr const char *Prelude = R"ir(
target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"
declare void @work(i32)
declare void @ended(i8, ptr)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare i32 @__C_specific_handler(...)
)ir";

/// The definition of \p Name in the LLVM C of \p Body, from its name to its
/// closing brace.
std::string printedFunction(const char *Body, llvm::StringRef Name) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(std::string(Prelude) + Body,
                                          Diagnostic, Context);
  if (!Module) {
    ADD_FAILURE() << Diagnostic.getMessage().str() << " at line "
                  << Diagnostic.getLineNo();
    return {};
  }
  std::string Verification;
  llvm::raw_string_ostream VerificationOS(Verification);
  if (llvm::verifyModule(*Module, &VerificationOS)) {
    ADD_FAILURE() << Verification;
    return {};
  }
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.TheArch = Arch::X64;
  Options.PreserveLLVMFunctionTypes = true;
  EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  OS.flush();
  // For the check that runs both: the IR and the C it prints, side by side.
  if (const char *Directory = std::getenv("NEVERD_SEH_LAYOUT_OUTPUT")) {
    const auto Write = [&](const char *Extension, llvm::StringRef Text) {
      std::error_code Error;
      llvm::raw_fd_ostream File(
          (llvm::Twine(Directory) + "/" + Name + Extension).str(), Error);
      EXPECT_FALSE(Error) << Error.message();
      File << Text;
    };
    Write(".ll", std::string(Prelude) + Body);
    Write(".c", Source);
  }
  const size_t Start = Source.find((Name + "(").str());
  if (Start == std::string::npos) {
    ADD_FAILURE() << Source;
    return {};
  }
  const size_t End = Source.find("\n}\n", Start);
  return Source.substr(Start, End == std::string::npos ? End : End + 3 - Start);
}

size_t countOf(llvm::StringRef Text, llvm::StringRef Needle) {
  size_t Count = 0;
  for (size_t At = Text.find(Needle); At != llvm::StringRef::npos;
       At = Text.find(Needle, At + 1))
    ++Count;
  return Count;
}

/// The text from the label \p Label to the next label.
llvm::StringRef blockAt(llvm::StringRef Function, llvm::StringRef Label) {
  const size_t At = Function.find(("\n" + Label + ":\n").str());
  if (At == llvm::StringRef::npos)
    return {};
  size_t End = At + 1;
  for (End = Function.find('\n', End); End != llvm::StringRef::npos;
       End = Function.find('\n', End + 1))
    if (End + 1 < Function.size() && Function[End + 1] != ' ' &&
        Function[End + 1] != '}')
      break;
  return Function.slice(At + 1, End);
}

// Two blocks in an outer scope with two blocks of an inner scope between
// them: each scope prints one try, around all of its blocks.
TEST(SEHSharedTryLayout, BlocksUnderTheSameScopesShareTheirTries) {
  const std::string Function = printedFunction(R"ir(
define i32 @nested() personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %outer.a unwind label %outer.pad
outer.a:
  invoke void @work(i32 1) to label %inner.begin unwind label %outer.pad
inner.begin:
  invoke void @llvm.seh.try.begin() to label %inner.a unwind label %inner.pad
inner.a:
  invoke void @work(i32 2) to label %inner.b unwind label %inner.pad
inner.b:
  invoke void @work(i32 3) to label %inner.end unwind label %inner.pad
inner.end:
  invoke void @llvm.seh.try.end() to label %outer.b unwind label %inner.pad
outer.b:
  invoke void @work(i32 4) to label %outer.end unwind label %outer.pad
outer.end:
  invoke void @llvm.seh.try.end() to label %done unwind label %outer.pad
done:
  ret i32 0
inner.pad:
  %inner.switch = catchswitch within none [label %inner.catch] unwind label %outer.pad
inner.catch:
  %inner.caught = catchpad within %inner.switch [ptr null]
  catchret from %inner.caught to label %inner.handler
inner.handler:
  br label %done
outer.pad:
  %outer.switch = catchswitch within none [label %outer.catch] unwind to caller
outer.catch:
  %outer.caught = catchpad within %outer.switch [ptr null]
  catchret from %outer.caught to label %outer.handler
outer.handler:
  br label %done
}
)ir",
                                               "nested");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "} __except ("), 2u) << Function;
  for (const char *Call : {"work(1)", "work(2)", "work(3)", "work(4)"})
    EXPECT_EQ(countOf(Function, Call), 1u) << Call << '\n' << Function;
  // The inner scope's try opens after the first call and closes before the
  // last, inside the outer one.
  const size_t Outer = Function.find("__try {");
  const size_t Inner = Function.find("__try {", Outer + 1);
  const size_t InnerEnd = Function.find("} __except (");
  const size_t OuterEnd = Function.find("} __except (", InnerEnd + 1);
  EXPECT_LT(Outer, Function.find("work(1)")) << Function;
  EXPECT_LT(Function.find("work(1)"), Inner) << Function;
  EXPECT_LT(Inner, Function.find("work(2)")) << Function;
  // The invoke and its normal successor share the same two scopes.
  EXPECT_NE(Function.find("work(2);\n            work(3);"), std::string::npos)
      << Function;
  EXPECT_LT(Function.find("work(3)"), InnerEnd) << Function;
  EXPECT_LT(InnerEnd, Function.find("work(4)")) << Function;
  EXPECT_LT(Function.find("work(4)"), OuterEnd) << Function;
}

// Two scopes one after the other: each block stands in the try of its own
// scope, though both are one try deep.
TEST(SEHSharedTryLayout, BlocksUnderDifferentScopesKeepTheirOwnTries) {
  const std::string Function = printedFunction(R"ir(
define i32 @siblings(i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %a unwind label %first.pad
a:
  invoke void @work(i32 1) to label %first.end unwind label %first.pad
first.end:
  invoke void @llvm.seh.try.end() to label %second.begin unwind label %first.pad
second.begin:
  invoke void @llvm.seh.try.begin() to label %b unwind label %second.pad
b:
  invoke void @work(i32 2) to label %b.next unwind label %second.pad
b.next:
  br i1 %early, label %leave, label %second.end
leave:
  ret i32 1
second.end:
  invoke void @llvm.seh.try.end() to label %done unwind label %second.pad
done:
  ret i32 0
first.pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
  br label %done
second.pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir",
                                               "siblings");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "} __except ("), 1u) << Function;
  EXPECT_EQ(countOf(Function, "} __finally {"), 1u) << Function;
  const std::vector<unsigned> First =
      printed_tries::at(Function, Function.find("work(1)"));
  const std::vector<unsigned> Second =
      printed_tries::at(Function, Function.find("work(2)"));
  ASSERT_EQ(First.size(), 1u) << Function;
  ASSERT_EQ(Second.size(), 1u) << Function;
  EXPECT_NE(First.front(), Second.front()) << Function;
  // The first try ends in the `__except`, the second in the `__finally`.
  EXPECT_LT(Function.find("} __except ("), Function.find("work(2)"))
      << Function;
  EXPECT_LT(Function.find("work(2)"), Function.find("} __finally {"))
      << Function;
}

// A scope that two paths enter at different blocks: the second block is
// jumped to from outside the scope, so it cannot stand inside the try the
// first block opened.  Each of the two opens its own.
TEST(SEHSharedTryLayout, ABlockJumpedToFromOutsideOpensItsOwnTry) {
  const std::string Function = printedFunction(R"ir(
define i32 @entered_twice(i1 %late) personality ptr @__C_specific_handler {
entry:
  br i1 %late, label %begin.b, label %begin.a
begin.a:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
begin.b:
  invoke void @llvm.seh.try.begin() to label %b unwind label %pad
a:
  invoke void @work(i32 1) to label %b unwind label %pad
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 0
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
  br label %done
}
)ir",
                                               "entered_twice");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "} __except ("), 2u) << Function;
  EXPECT_EQ(countOf(Function, "work(1)"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "work(2)"), 1u) << Function;
}

// Taking a block out of a shared try can leave another jump outside the try
// of its label: here the jump from the first block to the third, once the
// second, which code printed after all three jumps to, opens a try of its
// own.  The third then opens one too.
TEST(SEHSharedTryLayout, ASplitTryIsSplitAgainWhereAJumpNowEntersIt) {
  const std::string Function = printedFunction(R"ir(
define i32 @split_twice(i1 %late, i1 %skip) personality ptr @__C_specific_handler {
entry:
  br i1 %late, label %later, label %begin.a
begin.a:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %a.next unwind label %pad
a.next:
  br i1 %skip, label %c, label %b
b:
  invoke void @work(i32 2) to label %c unwind label %pad
c:
  invoke void @work(i32 3) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 0
later:
  call void @work(i32 9)
  br label %begin.b
begin.b:
  invoke void @llvm.seh.try.begin() to label %b unwind label %pad
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
  br label %done
}
)ir",
                                               "split_twice");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  for (const char *Call : {"work(1)", "work(2)", "work(3)", "work(9)"})
    EXPECT_EQ(countOf(Function, Call), 1u) << Call << '\n' << Function;
  // The third block is reached from the first block's try and from the
  // second's: it stands in neither.
  EXPECT_EQ(countOf(Function, "__try {"), 3u) << Function;
  EXPECT_EQ(printed_tries::depthOf(Function, "work(9)"), 0) << Function;
}

// An `__except` whose handler resumes inside its own scope, at the scope's
// second block: the clause stands outside its try, so that block cannot stay
// inside the try the first block opens.
TEST(SEHSharedTryLayout,
     AHandlerThatResumesInsideItsOwnScopeEntersFromOutside) {
  const std::string Function = printedFunction(R"ir(
define i32 @resumed() personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %b unwind label %pad
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 0
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
  invoke void @llvm.seh.try.begin() to label %b unwind label %pad
}
)ir",
                                               "resumed");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "} __except ("), 2u) << Function;
  // The normal and exceptional edges from the first try agree.
  // Only the retry from the second handler still needs the label.
  EXPECT_EQ(countOf(Function, "goto L_b;"), 1u) << Function;
  EXPECT_LT(Function.find("work(1);"), Function.find("L_b:")) << Function;
  EXPECT_LT(Function.find("L_b:"), Function.find("work(2);")) << Function;
  EXPECT_LT(Function.find("work(2);"), Function.find("goto L_b;")) << Function;
  EXPECT_EQ(countOf(Function, "goto "), 1u) << Function;
}

// Both normal values leave a single range. The out-of-line marker
// assigns a different PHI value but does not itself own another try.
TEST(SEHSharedTryLayout, APureEndMarkerKeepsItsValueOnTheConditionalEdge) {
  const std::string Function = printedFunction(R"ir(
declare void @llvm.sideeffect()
define i32 @ends(i1 %early, i1 %extra) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %choice unwind label %pad
choice:
  br i1 %early, label %fast, label %later
later:
  invoke void @work(i32 2) to label %again unwind label %pad
again:
  br i1 %extra, label %more, label %end
more:
  invoke void @work(i32 3) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
handler:
  ret i32 7
fast:
  call void @llvm.sideeffect()
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  %result = phi i32 [5, %fast], [6, %end]
  ret i32 %result
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "ends");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "} __except ("), 1u) << Function;
  EXPECT_EQ(countOf(Function, "L_fast"), 0u) << Function;
  EXPECT_EQ(countOf(Function, " = 5;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, " = 6;"), 1u) << Function;
  EXPECT_LT(Function.find("work(1);"), Function.find(" = 5;")) << Function;
  EXPECT_LT(Function.find(" = 5;"), Function.find("work(2);")) << Function;
  // The exit just past the clause skips the out-of-line handler.
  // An early choice keeps its copy, then takes that same exit.
  EXPECT_EQ(countOf(Function, "__leave;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "goto L_done;"), 1u) << Function;
  EXPECT_LT(Function.find(" = 5;"), Function.find("__leave;")) << Function;
  EXPECT_LT(Function.find("__leave;"), Function.find("work(2);")) << Function;
  EXPECT_LT(Function.find("} __except ("), Function.find("goto L_done;"))
      << Function;
  // The shared end still assigns once, after either route through the try.
  EXPECT_LT(Function.find("work(2);"), Function.find("work(3);")) << Function;
  EXPECT_LT(Function.find("work(3);"), Function.find(" = 6;")) << Function;
  EXPECT_LT(Function.find(" = 6;"), Function.find("} __except (")) << Function;
  EXPECT_LT(Function.find("} __except ("), Function.find("return 7;"))
      << Function;
}

TEST(SEHSharedTryLayout, TwoEndsCanShareTheTransferButNotTheValues) {
  const std::string Function = printedFunction(R"ir(
define i32 @paired(i1 %take) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %choice unwind label %pad
choice:
  br i1 %take, label %left, label %right
left:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
right:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  %value = phi i32 [5, %left], [6, %right]
  ret i32 %value
handler:
  ret i32 7
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "paired");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "goto L_done;"), 0u) << Function;
  EXPECT_EQ(countOf(Function, " = 5;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, " = 6;"), 1u) << Function;
  EXPECT_LT(Function.find("if (take)"), Function.find(" = 5;")) << Function;
  EXPECT_LT(Function.find(" = 5;"), Function.find("} else {")) << Function;
  EXPECT_LT(Function.find("} else {"), Function.find(" = 6;")) << Function;
  EXPECT_LT(Function.find(" = 6;"), Function.find("} __except (")) << Function;
  EXPECT_LT(Function.find("} __except ("), Function.find("return 7;"))
      << Function;
}

TEST(SEHSharedTryLayout, ARangeHandlerFallsThroughWithItsOwnValue) {
  const std::string Function = printedFunction(R"ir(
define i32 @range_result() personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  %result = phi i32 [3, %end], [4, %handler]
  ret i32 %result
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
  call void @work(i32 2)
  br label %done
}
)ir",
                                               "range_result");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "goto L_done;"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "L_done:"), 0u) << Function;
  EXPECT_LT(Function.find(" = 3;"), Function.find("} __except (")) << Function;
  EXPECT_LT(Function.find("} __except ("), Function.find("work(2);"))
      << Function;
  EXPECT_LT(Function.find("work(2);"), Function.find(" = 4;")) << Function;
  EXPECT_LT(Function.find(" = 4;"), Function.find("return result")) << Function;
  EXPECT_NE(Function.find("return result"), std::string::npos) << Function;
}

TEST(SEHSharedTryLayout, APrivateNormalAnchorCanFallIntoTheRangesReturn) {
  enum class Path { Anchor, Work, Copy, Shared, Repeat, Data };
  for (auto P : {Path::Anchor, Path::Work, Path::Copy, Path::Shared,
                 Path::Repeat, Path::Data}) {
    const auto Name = "range_anchor_" + std::to_string(static_cast<int>(P));
    SCOPED_TRACE(Name);
    std::string IR = "declare void @llvm.sideeffect()\n";
    const bool Result = P == Path::Copy || P == Path::Data;
    IR += Result ? "define i32 @" : "define void @";
    IR += Name + "(i1 %skip, i32 %input) personality ptr @__C_specific_handler "
                 "{\nentry:\n";
    if (P == Path::Repeat)
      IR += "  br label %begin\nbegin:\n";
    if (P == Path::Shared)
      IR += "  br i1 %skip, label %normal, label %begin\nbegin:\n";
    IR +=
        R"ir(  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %normal unwind label %pad
done:
)ir";
    if (Result) {
      IR += "  %r = phi i32 [ ";
      IR += P == Path::Copy ? "3" : "%input";
      IR += ", %normal ], [ 4, %handler ]\n  ret i32 %r\n";
    } else {
      IR += "  ret void\n";
    }
    IR += "normal:\n  call void @llvm.sideeffect()\n";
    if (P == Path::Work)
      IR += "  call void @work(i32 3)\n";
    IR += P == Path::Repeat ? "  br i1 %skip, label %begin, label %done\n"
                            : "  br label %done\n";
    IR += R"ir(pad:
  %sw = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %sw [ptr null]
  catchret from %caught to label %handler
handler:
  call void @work(i32 2)
  br label %done
}
)ir";
    const auto C = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(C.empty());
    EXPECT_EQ(jumpIntoATry(C), "") << C;
    EXPECT_EQ(countOf(C, "work(1);"), 1u) << C;
    EXPECT_EQ(countOf(C, "work(2);"), 1u) << C;
    EXPECT_LT(C.find("work(1);"), C.find("} __except (")) << C;
    EXPECT_LT(C.find("} __except ("), C.find("work(2);")) << C;
    EXPECT_EQ(countOf(C, "L_end:"), 0u) << C;
    EXPECT_EQ(countOf(C, "L_handler:"), 0u) << C;
    EXPECT_EQ(countOf(C, "L_entry:"), 0u) << C;
    if (P == Path::Repeat) {
      EXPECT_EQ(countOf(C, "goto L_begin;"), 1u) << C;
      EXPECT_EQ(countOf(C, "L_begin:"), 1u) << C;
      EXPECT_LT(C.find("L_begin:"), C.find("__try {")) << C;
    } else {
      EXPECT_EQ(countOf(C, "L_begin:"), 0u) << C;
    }
    if (Result) {
      EXPECT_EQ(countOf(C, " = 4;"), 1u) << C;
      EXPECT_LT(C.find("work(2);"), C.find(" = 4;")) << C;
      EXPECT_LT(C.find(" = 4;"), C.find("return r")) << C;
    }
    if (P == Path::Anchor || P == Path::Copy) {
      EXPECT_EQ(countOf(C, "goto "), 0u) << C;
      EXPECT_EQ(countOf(C, "L_normal:"), 0u) << C;
      EXPECT_EQ(countOf(C, "L_done:"), 0u) << C;
      EXPECT_LT(C.find("work(2);"), C.find("return")) << C;
      EXPECT_EQ(countOf(C, "return"), 1u) << C;
      if (P == Path::Copy) {
        EXPECT_EQ(countOf(C, " = 3;"), 1u) << C;
        EXPECT_LT(C.find("work(1);"), C.find(" = 3;")) << C;
        EXPECT_LT(C.find(" = 3;"), C.find("} __except (")) << C;
      }
    } else {
      EXPECT_NE(C.find("goto L_normal;"), std::string::npos) << C;
      EXPECT_NE(C.find("L_normal:"), std::string::npos) << C;
      if (P == Path::Work)
        EXPECT_LT(C.find("L_normal:"), C.find("work(3);")) << C;
      if (P == Path::Data) {
        EXPECT_EQ(countOf(C, " = input;"), 1u) << C;
        EXPECT_LT(C.find("L_normal:"), C.find(" = input;")) << C;
      }
    }
  }
}

TEST(SEHSharedTryLayout, ARangeHandlerMustSkipInterveningWork) {
  const std::string Function = printedFunction(R"ir(
define i32 @range_skip(i1 %take) personality ptr @__C_specific_handler {
entry:
  br i1 %take, label %begin, label %other
begin:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
other:
  call void @work(i32 3)
  br label %done
done:
  %result = phi i32 [3, %end], [4, %handler], [5, %other]
  ret i32 %result
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
  call void @work(i32 2)
  br label %done
}
)ir",
                                               "range_skip");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  const auto Handler = Function.find("work(2);");
  EXPECT_LT(Function.find("} __except ("), Handler) << Function;
  const auto Leave = Function.find("goto L_done;", Handler);
  EXPECT_LT(Handler, Leave) << Function;
  EXPECT_LT(Leave, Function.find("work(3);")) << Function;
  EXPECT_LT(Function.find("work(3);"), Function.find("L_done:")) << Function;
  EXPECT_NE(Function.find("L_done:"), std::string::npos) << Function;
}

TEST(SEHSharedTryLayout, TwoEndsCanSelectOneFlagWithoutNesting) {
  const std::string Function = printedFunction(R"ir(
define i32 @flag_choice(i1 %take) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %choice unwind label %pad
choice:
  br i1 %take, label %left, label %right
left:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
right:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  %flag = phi i32 [1, %right], [0, %left]
  ret i32 %flag
handler:
  ret i32 7
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "flag_choice");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "if (take)"), 0u) << Function;
  EXPECT_EQ(countOf(Function, " = (take) ? 0 : 1;"), 1u) << Function;
  EXPECT_LT(Function.find("work(1);"), Function.find(" = (take)")) << Function;
  EXPECT_LT(Function.find(" = (take)"), Function.find("} __except ("))
      << Function;
}

TEST(SEHSharedTryLayout, AShortEndArmKeepsTheNormalCleanupFlag) {
  const std::string Function = printedFunction(R"ir(
define i32 @short_cleanup(i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %head unwind label %pad
head:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %early, label %fast, label %other
other:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  %value = phi i32 [ 5, %fast ], [ 6, %end ]
  ret i32 %value
pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir",
                                               "short_cleanup");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "} __finally {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "neverd_seh_normal = 0;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "neverd_seh_normal = 1;"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "L_fast"), 0u) << Function;
  // Both exits set the flag, but only the early one skips work.
  EXPECT_EQ(countOf(Function, "goto "), 0u) << Function;
  EXPECT_EQ(countOf(Function, "L_done"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "__leave;"), 1u) << Function;
  EXPECT_LT(Function.find("__leave;"), Function.find("work(2);")) << Function;
  EXPECT_LT(Function.rfind("neverd_seh_normal = 1;"),
            Function.find("} __finally {"))
      << Function;
  const auto Set = Function.find("neverd_seh_normal = 1;");
  EXPECT_LT(Function.find(" = 5;"), Set) << Function;
  EXPECT_LT(Set, Function.find("__leave;")) << Function;
  EXPECT_LT(Set, Function.find("work(2);")) << Function;
  EXPECT_LT(Function.find("work(2);"), Function.find(" = 6;")) << Function;
  EXPECT_LT(Function.find(" = 6;"), Function.rfind("neverd_seh_normal = 1;"))
      << Function;
}

TEST(SEHSharedTryLayout, TheCheckedEntryCanBypassAPrivateTryPrefix) {
  enum class Path { Plain, Narrow, Read, Preparation, TwoExits };
  for (bool Flip : {false, true})
    for (auto P : {Path::Plain, Path::Narrow, Path::Read, Path::Preparation,
                   Path::TwoExits}) {
      const std::string Name = std::string("skip_protected_") +
                               (Flip ? "first_" : "last_") +
                               std::to_string(static_cast<int>(P));
      SCOPED_TRACE(Name);
      auto Edge = [&](const char *Test, const char *Yes, const char *No) {
        return std::string("  br i1 %") + Test + ", label %" +
               (Flip ? No : Yes) + ", label %" + (Flip ? Yes : No) + "\n";
      };
      std::string IR =
          "define i32 @" + Name +
          R"ir((i32 %mode, i64 %wide, ptr %ptr, i1 %pass, i1 %run, i1 %stop) personality ptr @__C_specific_handler {
entry:
)ir";
      if (P == Path::Read)
        IR += "  %v = load volatile i32, ptr %ptr\n";
      if (P == Path::Narrow)
        IR += "  %v = trunc i64 %wide to i32\n";
      IR += (P == Path::Narrow || P == Path::Read)
                ? "  %which = icmp eq i32 %v, 0\n"
                : "  %which = icmp eq i32 %mode, 0\n";
      IR += Edge("which", "check", "begin.a");
      IR += "check:\n  call void @work(i32 9)\n";
      IR += Edge("pass", "begin.b", "reject");
      IR += R"ir(reject:
  ret i32 3
begin.a:
  invoke void @llvm.seh.try.begin() to label %gate unwind label %pad
begin.b:
  invoke void @llvm.seh.try.begin() to label %join unwind label %pad
gate:
)ir";
      if (P == Path::Preparation)
        IR += "  call void @work(i32 4)\n";
      IR += Edge("run", "act", "join");
      IR += R"ir(act:
  invoke void @work(i32 1) to label %after unwind label %pad
after:
  call void @work(i32 8)
)ir";
      const bool Two = P == Path::TwoExits;
      IR += Edge("stop", "end", Two ? "again" : "join");
      if (Two) {
        IR += R"ir(again:
  invoke void @work(i32 4) to label %test unwind label %pad
test:
  call void @work(i32 10)
)ir";
        IR += Edge("pass", "end", "join");
      }
      IR += R"ir(join:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  %answer = phi i32 [ 6, %after ], [ 5, %join ])ir";
      if (Two)
        IR += ", [ 9, %test ]";
      IR += R"ir(
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 %answer
handler:
  call void @work(i32 7)
  ret i32 7
pad:
  %s = catchswitch within none [label %catch] unwind to caller
catch:
  %c = catchpad within %s [ptr null]
  catchret from %c to label %handler
}
)ir";
      const auto C = printedFunction(IR.c_str(), Name);
      ASSERT_FALSE(C.empty());
      EXPECT_EQ(jumpIntoATry(C), "") << C;
      for (const char *Work : {"work(9);", "work(1);", "work(8);", "work(2);"})
        EXPECT_EQ(countOf(C, Work), 1u) << C;
      if (P == Path::Plain || P == Path::TwoExits || P == Path::Preparation)
        EXPECT_LT(C.find(Flip ? "if (mode != 0)" : "if (mode == 0)"),
                  C.find("work(9);"))
            << C;
      EXPECT_LT(C.find("work(9);"), C.find("return 3;")) << C;
      EXPECT_LT(C.find("return 3;"), C.find("__try {")) << C;
      EXPECT_LT(C.find("work(1);"), C.find("work(8);")) << C;
      if (P == Path::Plain || P == Path::Narrow || Two) {
        EXPECT_EQ(countOf(C, "goto "), 0u) << C;
        EXPECT_EQ(countOf(C, "__try {"), 1u) << C;
        EXPECT_EQ(countOf(C, "work(7);"), 1u) << C;
        EXPECT_EQ(countOf(C, "L_handler:"), 0u) << C;
        EXPECT_LT(C.find("} __except ("), C.find("work(7);")) << C;
        EXPECT_LT(C.find("work(7);"), C.find("return 7;")) << C;
        EXPECT_LT(C.find("return 7;"), C.find("return answer")) << C;
        EXPECT_EQ(countOf(C, "__leave;"), Two ? 2u : 1u) << C;
        if (Two) {
          EXPECT_LT(C.find("__leave;"), C.find("work(4);")) << C;
          EXPECT_LT(C.find("work(4);"), C.find("work(10);")) << C;
          EXPECT_LT(C.find("work(10);"), C.find(" = 9;")) << C;
          EXPECT_LT(C.find(" = 9;"), C.rfind("__leave;")) << C;
          EXPECT_LT(C.rfind("__leave;"), C.find("work(2);")) << C;
        }
        EXPECT_EQ(countOf(C, " && "), 1u) << C;
        EXPECT_LT(C.find("__try {"), C.find(" && ")) << C;
        EXPECT_LT(C.find(" && "), C.find("work(1);")) << C;
        EXPECT_LT(C.find("work(8);"), C.find(" = 6;")) << C;
        EXPECT_LT(C.find(" = 6;"), C.find("__leave;")) << C;
        EXPECT_LT(C.find("__leave;"), C.find("work(2);")) << C;
        EXPECT_LT(C.find("work(2);"), C.find(" = 5;")) << C;
        EXPECT_LT(C.find(" = 5;"), C.find("} __except (")) << C;
      } else {
        EXPECT_NE(C.find("goto L_join;"), std::string::npos) << C;
        EXPECT_EQ(countOf(C, "__try {"), 2u) << C;
        EXPECT_EQ(countOf(C, "goto L_handler;"), 2u) << C;
        EXPECT_EQ(countOf(C, "work(7);"), 1u) << C;
        if (P == Path::Preparation)
          EXPECT_EQ(countOf(C, "work(4);"), 1u) << C;
      }
    }
}

TEST(SEHSharedTryLayout, AGuardMayReturnBeforeTheFirstTry) {
  for (bool Skip : {false, true}) {
    for (bool Shared : {false, true}) {
      SCOPED_TRACE(Skip);
      SCOPED_TRACE(Shared);
      const std::string Name = std::string("before_first_") +
                               (Skip ? "skip" : "run") +
                               (Shared ? "_shared" : "_local");
      const auto IR =
          std::string(R"ir(
define i32 @)ir") +
          Name +
          R"ir((i1 %ready, i1 %more) personality ptr @__C_specific_handler {
entry:
  call void @work(i32 8)
  br i1 %ready, )ir" +
          (Skip ? "label %begin.a, label %check"
                : "label %check, label %begin.a") +
          R"ir(
check:
  call void @work(i32 9)
  br i1 %more, )ir" +
          (Skip ? "label %begin.b, label %reject"
                : "label %reject, label %begin.b") +
          R"ir(
reject:
  ret i32 3
begin.a:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
begin.b:
  invoke void @llvm.seh.try.begin() to label %b unwind label %pad
a:
  invoke void @work(i32 1) to label %b unwind label %pad
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 5
handler:
  call void @work(i32 7)
  )ir" + (Shared ? "br label %reject" : "ret i32 7") +
          R"ir(
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
      const auto Text = printedFunction(IR.c_str(), Name);
      ASSERT_FALSE(Text.empty());
      EXPECT_EQ(jumpIntoATry(Text), "") << Text;
      EXPECT_EQ(countOf(Text, "work(8);"), 1u) << Text;
      EXPECT_EQ(countOf(Text, "work(9);"), 1u) << Text;
      EXPECT_EQ(countOf(Text, "return 3;"), 1u) << Text;
      EXPECT_EQ(countOf(Text, "goto L_b;"), 1u) << Text;
      EXPECT_EQ(countOf(Text, "L_entry:"), 0u) << Text;
      EXPECT_EQ(countOf(Text, "L_b:"), 1u) << Text;
      if (Shared) {
        EXPECT_EQ(countOf(Text, "goto L_reject;"), 1u) << Text;
        EXPECT_EQ(countOf(Text, "L_reject:"), 1u) << Text;
        continue;
      }
      EXPECT_EQ(countOf(Text, "goto L_a;"), 0u) << Text;
      EXPECT_EQ(countOf(Text, "L_reject:"), 0u) << Text;
      const auto Outer = Text.find(Skip ? "if (!(ready)) {" : "if (ready) {");
      const auto Inner = Text.find(Skip ? "if (more) {" : "if (!(more)) {");
      EXPECT_LT(Text.find("work(8);"), Outer) << Text;
      EXPECT_LT(Outer, Text.find("work(9);")) << Text;
      EXPECT_LT(Text.find("work(9);"), Inner) << Text;
      EXPECT_LT(Inner, Text.find("goto L_b;")) << Text;
      EXPECT_LT(Text.find("goto L_b;"), Text.find("return 3;")) << Text;
      EXPECT_LT(Text.find("return 3;"), Text.find("__try {")) << Text;
    }
  }
}

TEST(SEHSharedTryLayout, APrivateCheckMayReturnBeforeEitherTry) {
  enum class Exit { Direct, Split, WithWork };
  for (bool Skip : {false, true}) {
    for (auto Path : {Exit::Direct, Exit::Split, Exit::WithWork}) {
      const bool Split = Path == Exit::Split;
      const bool Work = Path == Exit::WithWork;
      const std::string Name = std::string("guarded_result_") +
                               (Skip ? "skip_" : "run_") +
                               (Split  ? "split"
                                : Work ? "work"
                                       : "direct");
      SCOPED_TRACE(Name);
      const std::string Result = std::string(R"ir(
result:
  %value = phi i32 [ 3, %check ], [ 5, %done ]
  )ir") + (Work ? "call void @work(i32 6)" : "") +
                                 R"ir(
  ret i32 %value
)ir";
      const std::string Early = Split ? "reject" : "result";
      const std::string IR =
          std::string("define i32 @") + Name +
          R"ir((i1 %ready, i1 %more) personality ptr @__C_specific_handler {
entry:
  call void @work(i32 8)
  br i1 %ready, )ir" +
          (Skip ? "label %begin.a, label %check"
                : "label %check, label %begin.a") +
          R"ir(
check:
  call void @work(i32 9)
  br i1 %more, )ir" +
          (Skip ? "label %begin.b, label %" + Early
                : "label %" + Early + ", label %begin.b") +
          "\n" + (Split ? "reject:\n  br label %result\n" : Result) + R"ir(
begin.b:
  invoke void @llvm.seh.try.begin() to label %b unwind label %pad
begin.a:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %b unwind label %pad
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  call void @work(i32 10)
  br label %result
)ir" +
          (Split ? R"ir(
result:
  %value = phi i32 [ 3, %reject ], [ 5, %done ]
  ret i32 %value
)ir"
                 : "") +
          R"ir(
handler:
  ret i32 7
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
      const auto C = printedFunction(IR.c_str(), Name);
      ASSERT_FALSE(C.empty());
      EXPECT_EQ(jumpIntoATry(C), "") << C;
      for (int Id : {1, 2, 8, 9, 10})
        EXPECT_EQ(countOf(C, "work(" + std::to_string(Id) + ");"), 1u) << C;
      EXPECT_EQ(countOf(C, "return 7;"), 1u) << C;
      EXPECT_EQ(countOf(C, "return value"), 1u) << C;
      if (Work) {
        EXPECT_EQ(countOf(C, "work(6);"), 1u) << C;
        EXPECT_EQ(countOf(C, "return 3;"), 0u) << C;
        EXPECT_LT(C.find("work(6);"), C.find("return value")) << C;
        continue;
      }
      EXPECT_EQ(countOf(C, "return 3;"), 1u) << C;
      EXPECT_EQ(countOf(C, "goto L_result;"), 0u) << C;
      EXPECT_EQ(countOf(C, "goto L_reject;"), 0u) << C;
      EXPECT_EQ(countOf(C, "goto L_a;"), 0u) << C;
      EXPECT_EQ(countOf(C, "goto L_b;"), 1u) << C;
      EXPECT_LT(C.find("work(8);"), C.find("work(9);")) << C;
      EXPECT_LT(C.find("work(9);"), C.find("goto L_b;")) << C;
      EXPECT_LT(C.find("goto L_b;"), C.find("return 3;")) << C;
      EXPECT_NE(C.find(Skip ? "if (!(ready)) {" : "if (ready) {"),
                std::string::npos)
          << C;
      EXPECT_NE(C.find(Skip ? "if (more) {" : "if (!(more)) {"),
                std::string::npos)
          << C;
      EXPECT_LT(C.find("work(9);"), C.find("return 3;")) << C;
      EXPECT_LT(C.find("return 3;"), C.find("__try {")) << C;
      EXPECT_LT(C.find("work(10);"), C.find("return value")) << C;
    }
  }
}

TEST(SEHSharedTryLayout, APrivateFrameResetCanEndEachExcept) {
  enum class Reset { Plain, Volatile, Call, Argument, Many };
  for (auto Mode : {Reset::Plain, Reset::Volatile, Reset::Call, Reset::Argument,
                    Reset::Many}) {
    const auto Name = "reset_tail_" + std::to_string(static_cast<int>(Mode));
    SCOPED_TRACE(Name);
    const bool Many = Mode == Reset::Many;
    const unsigned Count = Many ? 4 : 2;
    const auto IR =
        std::string("define i64 @") + Name +
        R"ir((i1 %late, i1 %first, i1 %next, ptr %other) personality ptr @__C_specific_handler {
entry:
  %frame = alloca [2 x i32], align 4
  call void @ended(i8 0, ptr %frame)
  )ir" +
        (Many ? R"ir(br i1 %first, label %begin.c, label %test
test:
  br i1 %next, label %begin.d, label %choose
begin.c:
  invoke void @llvm.seh.try.begin() to label %c unwind label %pad
begin.d:
  invoke void @llvm.seh.try.begin() to label %d unwind label %pad
c:
  invoke void @work(i32 4) to label %d unwind label %pad
d:
  invoke void @work(i32 5) to label %a unwind label %pad
choose:
  )ir"
              : "") +
        R"ir(br i1 %late, label %begin.b, label %begin.a
begin.a:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
begin.b:
  invoke void @llvm.seh.try.begin() to label %b unwind label %pad
a:
  invoke void @work(i32 1) to label %b unwind label %pad
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %convert unwind label %pad
convert:
  %local = phi i32 [ 5, %end ], [ 0, %handler ]
  %view = zext i32 %local to i64
  br label %done
done:
  %value = phi i64 [ %view, %convert ]
  ret i64 %value
handler:
  %slot = getelementptr i32, ptr )ir" +
        (Mode == Reset::Argument ? "%other" : "%frame") + R"ir(, i64 1
  )ir" + (Mode == Reset::Call ? "call void @work(i32 3)\n  " : "") +
        "store " + (Mode == Reset::Volatile ? "volatile " : "") +
        R"ir(i32 0, ptr %slot, align 4
  br label %convert
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
    const auto C = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(C.empty());
    const bool Plain = Mode == Reset::Plain;
    EXPECT_EQ(jumpIntoATry(C), "") << C;
    EXPECT_EQ(countOf(C, "__try {"), Count) << C;
    EXPECT_EQ(countOf(C, "} __except ("), Count) << C;
    EXPECT_EQ(countOf(C, "goto L_handler;"), Plain ? 0u : Count) << C;
    EXPECT_EQ(countOf(C, "L_handler:"), Plain ? 0u : 1u) << C;
    EXPECT_EQ(countOf(C, "return 0;"), Plain ? Count : 1u) << C;
    EXPECT_EQ(countOf(C, "work(3);"), Mode == Reset::Call ? 1u : 0u) << C;
    if (Plain) {
      size_t At = 0;
      for (unsigned I = 0; I < Count; ++I) {
        const auto Catch = C.find("} __except (", At);
        const auto ResetAt = C.find(" = 0;", Catch);
        const auto Finish = C.find("return 0;", ResetAt);
        const auto End = C.find("\n    }", Catch);
        EXPECT_NE(End, std::string::npos) << C;
        EXPECT_LT(Catch, ResetAt) << C;
        EXPECT_LT(ResetAt, Finish) << C;
        EXPECT_LT(Finish, End) << C;
        At = End;
      }
    }
  }
}

TEST(SEHSharedTryLayout, AHandlerCanReturnItsConvertedLiteralWithoutTheJoin) {
  auto Check = [](const std::string &Name, const std::string &Ty,
                  const std::string &Incoming, const std::string &Cast,
                  const char *Expected, const std::string &AtJoin = "",
                  const std::string &AtResult = "", bool Shared = false) {
    SCOPED_TRACE(Name);
    const std::string First =
        Shared ? "br i1 %skip, label %direct, label %outer\ndirect:\n  br "
                 "label %done\nouter:\n  "
               : "";
    const std::string View =
        Cast.empty() ? "" : "%view = " + Cast + " i32 %local to " + Ty;
    const auto IR =
        "\ndefine " + Ty + " @" + Name +
        R"ir((i1 %late, i1 %skip, i32 %input) personality ptr @__C_specific_handler {
entry:
  )ir" + First +
        R"ir(br i1 %late, label %begin.b, label %begin.a
begin.a:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
begin.b:
  invoke void @llvm.seh.try.begin() to label %b unwind label %pad
a:
  invoke void @work(i32 1) to label %b unwind label %pad
handler:
  call void @work(i32 3)
  br label %convert
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %convert unwind label %pad
convert:
  %local = phi i32 [ 5, %end ], [ )ir" +
        Incoming + R"ir(, %handler ]
  )ir" + AtJoin +
        "\n  " + View + R"ir(
  br label %done
done:
  %value = phi )ir" +
        Ty + " [ " + (View.empty() ? "%local" : "%view") + ", %convert ]" +
        (Shared ? ", [ 9, %direct ]" : "") + "\n  " + AtResult + "\n  ret " +
        Ty + R"ir( %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
    const auto Text = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(Text.empty());
    EXPECT_EQ(jumpIntoATry(Text), "") << Text;
    EXPECT_EQ(countOf(Text, "__try {"), 2u) << Text;
    EXPECT_EQ(countOf(Text, "} __except ("), 2u) << Text;
    EXPECT_EQ(countOf(Text, "work(3);"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "    work("),
              3u + !AtJoin.empty() + !AtResult.empty())
        << Text;
    EXPECT_EQ(countOf(Text, "goto L_handler;"), 2u) << Text;
    EXPECT_LT(Text.find("return "), Text.find("L_handler:")) << Text;
    EXPECT_LT(Text.find("L_handler:"), Text.find("work(3);")) << Text;
    if (Expected) {
      EXPECT_EQ(countOf(Text, Expected), 1u) << Text;
      EXPECT_LT(Text.find("work(3);"), Text.find(Expected)) << Text;
      EXPECT_EQ(countOf(Text, "return "), 2u + Shared) << Text;
      EXPECT_EQ(countOf(Text, "return 9;"), static_cast<unsigned>(Shared))
          << Text;
      EXPECT_EQ(Text.find("goto L_convert;"), std::string::npos) << Text;
    } else {
      EXPECT_EQ(countOf(Text, "return "), 1u) << Text;
      EXPECT_LT(Text.find("work(3);"), Text.find("goto L_convert;")) << Text;
      EXPECT_EQ(countOf(Text, "goto L_convert;"), 1u) << Text;
    }
  };
  Check("zero_edge", "i64", "-1", "zext", "return 4294967295;");
  Check("signed_edge", "i64", "-1", "sext", "return -1;");
  Check("narrow_edge", "i16", "65539", "trunc", "return 3;");
  Check("copy_edge", "i32", "-1", "", "return -1;");
  Check("shared_result", "i64", "0", "zext", "return 0;", "", "", true);
  Check("extra_join_work", "i64", "-1", "zext", nullptr,
        "call void @work(i32 4)");
  Check("extra_return_work", "i64", "-1", "zext", nullptr, "",
        "call void @work(i32 4)");
  Check("second_use", "i64", "0", "zext", nullptr,
        "call void @work(i32 %local)");
  Check("live_input", "i64", "%input", "zext", nullptr);
  Check("constrained_edge", "i64", "7", "zext nneg", nullptr);
}

TEST(SEHSharedTryLayout, TheCommonHandlerCanFollowBothNormalPaths) {
  for (bool Work : {false, true}) {
    SCOPED_TRACE(Work);
    const std::string Name = Work ? "separate_work" : "separate_edges";
    const auto IR = std::string(R"ir(
define i32 @)ir") + Name +
                    R"ir((i1 %late) personality ptr @__C_specific_handler {
entry:
  br i1 %late, label %begin.b, label %begin.a
begin.a:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
begin.b:
  invoke void @llvm.seh.try.begin() to label %b unwind label %pad
a:
  invoke void @work(i32 1) to label %b unwind label %pad
handler:
  call void @work(i32 3)
  br label %done
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  %value = phi i32 [ 5, %end ], [ 7, %handler ]
  )ir" + (Work ? "call void @work(i32 4)" : "") +
                    R"ir(
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
    const auto Text = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(Text.empty());
    EXPECT_EQ(jumpIntoATry(Text), "") << Text;
    EXPECT_EQ(countOf(Text, "__try {"), 2u) << Text;
    EXPECT_EQ(countOf(Text, "} __except ("), 2u) << Text;
    EXPECT_EQ(countOf(Text, "work(1);"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "work(2);"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "work(3);"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "work(4);"), Work ? 1u : 0u) << Text;
    EXPECT_EQ(countOf(Text, "goto L_b;"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "goto L_handler;"), 2u) << Text;
    EXPECT_LT(Text.find("work(1);"), Text.find("L_b:")) << Text;
    EXPECT_LT(Text.find("L_b:"), Text.find("work(2);")) << Text;
    EXPECT_LT(Text.find("work(2);"), Text.find(" = 5;")) << Text;
    EXPECT_LT(Text.find(" = 5;"), Text.find("L_done:")) << Text;
    EXPECT_LT(Text.find("L_done:"), Text.find("return ")) << Text;
    EXPECT_LT(Text.find("return "), Text.find("L_handler:")) << Text;
    EXPECT_LT(Text.find("L_handler:"), Text.find("work(3);")) << Text;
    EXPECT_LT(Text.find("work(3);"), Text.find(" = 7;")) << Text;
    EXPECT_LT(Text.find(" = 7;"), Text.find("goto L_done;")) << Text;
  }
}

// The handler label is physically next, but the normal path must
// still jump over it. The handler in turn must skip that jump.
TEST(SEHSharedTryLayout, ANearbyHandlerSkipsADifferentNormalExit) {
  const std::string Function = printedFunction(R"ir(
define i32 @separate(i1 %second) personality ptr @__C_specific_handler {
entry:
  br i1 %second, label %begin.b, label %begin.a
begin.a:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
begin.b:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %next unwind label %pad
next:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
handler:
  ret i32 7
done:
  ret i32 5
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "separate");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "} __except ("), 1u) << Function;
  EXPECT_NE(
      Function.find("goto L_handler;\n    }\n    goto L_done;\nL_handler:"),
      std::string::npos)
      << Function;
  EXPECT_LT(Function.find("L_handler:"), Function.find("return 7;"))
      << Function;
  EXPECT_LT(Function.find("return 7;"), Function.find("L_done:")) << Function;
  EXPECT_LT(Function.find("L_done:"), Function.find("return 5;")) << Function;
}

TEST(SEHSharedTryLayout, OneExceptionCodeCanCoverASplitOuterCatch) {
  enum class Path { Same, DifferentFilter, Constant, Work, OtherHandler, Tail };
  for (auto P : {Path::Same, Path::DifferentFilter, Path::Constant, Path::Work,
                 Path::OtherHandler, Path::Tail}) {
    const auto Name = "split_filter_" + std::to_string(static_cast<int>(P));
    SCOPED_TRACE(Name);
    std::string IR = "declare i32 @llvm.eh.exceptioncode(token)\n"
                     "declare void @llvm.sideeffect()\n"
                     "declare i32 @filter(ptr)\n"
                     "define i32 @" +
                     Name + R"ir(() personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %inner unwind label %first
inner:
  invoke void @llvm.seh.try.begin() to label %a unwind label %cleanup
a:
  invoke void @work(i32 1) to label %finish unwind label %cleanup
finish:
  invoke void @llvm.seh.try.end() to label %end unwind label %cleanup
end:
  invoke void @llvm.seh.try.end() to label %again unwind label %first
again:
  invoke void @llvm.seh.try.begin() to label %b unwind label %second
b:
  invoke void @work(i32 2) to label %exit unwind label %second
exit:
  invoke void @llvm.seh.try.end() to label %done unwind label %second
done:
  ret i32 0
cleanup:
  %p = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %p) ]
  cleanupret from %p unwind label %first
first:
  %s = catchswitch within none [label %earlier] unwind to caller
earlier:
  %one = catchpad within %s [ptr null]
  %x = call i32 @llvm.eh.exceptioncode(token %one)
  call void @llvm.sideeffect() [ "neverd.windows.eh.provenance"(i32 2, i8 1, i8 2, i64 4096, i64 8192, i32 1, i32 0, i64 12288, i32 0), "funclet"(token %one) ]
  catchret from %one to label %handler
second:
  %t = catchswitch within none [label %later] unwind to caller
later:
  %two = catchpad within %t [ptr )ir";
    IR += P == Path::DifferentFilter ? "@filter" : "null";
    IR += R"ir(]
  %y = call i32 @llvm.eh.exceptioncode(token %two)
  call void @llvm.sideeffect() [ "neverd.windows.eh.provenance"(i32 2, i8 1, i8 2, i64 4096, i64 8192, i32 2, i32 0, i64 )ir";
    IR += P == Path::OtherHandler ? "16384" : "12288";
    IR += ", i32 0), \"funclet\"(token %two) ]\n";
    if (P == Path::Work)
      IR += "  call void @work(i32 3) [ \"funclet\"(token %two) ]\n";
    IR += R"ir(  catchret from %two to label %handler
handler:
  %value = phi i32 [ %x, %earlier ], [ )ir";
    IR += P == Path::Constant ? "9" : "%y";
    IR += ", %later ]\n";
    if (P == Path::Tail)
      IR += "  call void @work(i32 4)\n";
    IR += "  ret i32 %value\n}\n";
    const auto C = printedFunction(IR.c_str(), Name);
    EXPECT_EQ(jumpIntoATry(C), "") << C;
    EXPECT_EQ(countOf(C, "work(1);"), 1u) << C;
    EXPECT_EQ(countOf(C, "work(2);"), 1u) << C;
    EXPECT_EQ(countOf(C, "} __finally {"), 1u) << C;
    EXPECT_LT(C.find("work(1);"), C.find("} __finally {")) << C;
    EXPECT_LT(C.find("} __finally {"), C.find("work(2);")) << C;
    if (P == Path::Tail) {
      EXPECT_EQ(countOf(C, "} __except ("), 1u) << C;
      EXPECT_EQ(countOf(C, "work(4);"), 1u) << C;
      EXPECT_LT(C.find("return 0;"), C.find("work(4);")) << C;
      EXPECT_LT(C.find("goto L_handler;"), C.find("return 0;")) << C;
      continue;
    }
    if (P != Path::Same) {
      EXPECT_EQ(countOf(C, "} __except ("), 2u) << C;
      EXPECT_LT(C.find("} __except ("), C.find("work(2);")) << C;
      if (P == Path::Work)
        EXPECT_EQ(countOf(C, "work(3);"), 1u) << C;
      continue;
    }
    EXPECT_EQ(countOf(C, "} __except ("), 1u) << C;
    EXPECT_EQ(countOf(C, "GetExceptionCode()"), 1u) << C;
    EXPECT_LT(C.find("work(2);"), C.find("} __except (")) << C;
    EXPECT_LT(C.find("} __except ("), C.find("GetExceptionCode()")) << C;
    EXPECT_EQ(countOf(C, "goto "), 0u) << C;
  }
}

TEST(SEHSharedTryLayout, AFailingCallNeedsTheWholeChainOfHandlers) {
  enum class Path { Same, Frame, Work, Record, Action, Other };
  for (Path P : {Path::Same, Path::Frame, Path::Work, Path::Record,
                 Path::Action, Path::Other}) {
    const std::string Name =
        "two_layers_" + std::to_string(static_cast<int>(P));
    SCOPED_TRACE(Name);
    std::string IR =
        "declare void @halt() noreturn\n"
        "declare void @outer(i64)\n"
        "declare void @different(i64)\n"
        "declare void @llvm.sideeffect()\n"
        "define i32 @" +
        Name +
        R"ir((ptr %frame, ptr %other, i1 %fail) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %start unwind label %a
start:
  invoke void @llvm.seh.try.begin() to label %check unwind label %b
check:
  br i1 %fail, label %escape, label %run
run:
  invoke void @work(i32 1) to label %end unwind label %b
end:
  invoke void @llvm.seh.try.end() to label %exit unwind label %b
exit:
  invoke void @llvm.seh.try.end() to label %done unwind label %a
done:
  ret i32 4
escape:
  invoke void @llvm.seh.try.end() to label %leave unwind label %b
leave:
  invoke void @llvm.seh.try.end() to label %again unwind label %a
again:
  invoke void @llvm.seh.try.begin() to label %inside unwind label %c
inside:
  invoke void @llvm.seh.try.begin() to label %fatal unwind label %d
fatal:
)ir";
    if (P == Path::Work)
      IR += "  %live = load volatile i8, ptr %frame\n";
    IR += R"ir(  invoke void @halt() to label %dead unwind label %d
dead:
  unreachable
a:
  %p = cleanuppad within none []
  %x = ptrtoint ptr %frame to i64
  call void @outer(i64 %x) [ "funclet"(token %p) ]
  cleanupret from %p unwind to caller
b:
  %q = cleanuppad within none []
  call void @llvm.sideeffect() [ "neverd.windows.eh.provenance"(i32 2, i8 1, i8 2, i64 4096, i64 0, i32 1, i32 0, i64 8192, i32 2), "funclet"(token %q) ]
  invoke void @ended(i8 1, ptr %frame) [ "funclet"(token %q) ] to label %back unwind label %a
back:
  cleanupret from %q unwind label %a
c:
  %r = cleanuppad within none []
)ir";
    IR += P == Path::Frame ? "  %y = ptrtoint ptr %other to i64\n"
                           : "  %y = ptrtoint ptr %frame to i64\n";
    IR += P == Path::Other ? "  call void @different" : "  call void @outer";
    IR += R"ir((i64 %y) [ "funclet"(token %r) ]
  cleanupret from %r unwind to caller
d:
  %s = cleanuppad within none []
  call void @llvm.sideeffect() [ "neverd.windows.eh.provenance"(i32 2, i8 1, i8 2, i64 4096, i64 0, i32 3, i32 0, i64 )ir";
    IR += P == Path::Record ? "8288" : "8192";
    IR += R"ir(, i32 2), "funclet"(token %s) ]
  invoke void @ended(i8 )ir";
    IR += P == Path::Action ? "0" : "1";
    IR +=
        R"ir(, ptr %frame) [ "funclet"(token %s) ] to label %finish unwind label %c
finish:
  cleanupret from %s unwind label %c
}
)ir";
    const auto C = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(C.empty());
    EXPECT_EQ(jumpIntoATry(C), "") << C;
    EXPECT_EQ(countOf(C, "halt();"), 1u) << C;
    EXPECT_EQ(countOf(C, "__builtin_unreachable();"), 1u) << C;
    const bool Same = P == Path::Same;
    EXPECT_EQ(countOf(C, "goto L_done;"), 0u) << C;
    EXPECT_EQ(countOf(C, "goto L_fatal;"), Same ? 0u : 1u) << C;
    EXPECT_LT(C.find("work(1);"), C.find("} __finally {")) << C;
    EXPECT_LT(C.find("outer("), C.find("return 4;")) << C;
    EXPECT_EQ(countOf(C, "} __finally {"), Same ? 2u : 4u) << C;
    EXPECT_EQ(countOf(C, "ended("), Same ? 1u : 2u) << C;
    EXPECT_EQ(C.find("halt();") < C.find("work(1);"), Same) << C;
    if (Same) {
      EXPECT_EQ(countOf(C, "goto "), 0u) << C;
      EXPECT_LT(C.find("__builtin_unreachable();"),
                C.find("neverd_seh_normal = 1;"))
          << C;
      EXPECT_LT(C.find("ended("), C.find("outer(")) << C;
    }
  }
}

TEST(SEHSharedTryLayout, APrivateFailureCanUseTheSameOutlinedFinally) {
  enum class Path { Take, Skip, Shared, Other, Address, Extra };
  for (auto P : {Path::Take, Path::Skip, Path::Shared, Path::Other,
                 Path::Address, Path::Extra}) {
    const std::string Name = "fail_edge_" + std::to_string(static_cast<int>(P));
    SCOPED_TRACE(Name);
    std::string IR =
        "declare void @halt() noreturn\n"
        "declare void @different(i8, ptr)\n"
        "define i32 @" +
        Name +
        R"ir((ptr %frame, i1 %fail, i1 %side) personality ptr @__C_specific_handler {
entry:
)ir";
    IR += P == Path::Shared ? "  br i1 %side, label %other, label %start\n"
                            : "  br label %start\n";
    IR += R"ir(
start:
  invoke void @llvm.seh.try.begin() to label %check unwind label %first
check:
)ir";
    IR += P == Path::Skip ? "  br i1 %fail, label %run, label %escape\n"
                          : "  br i1 %fail, label %escape, label %run\n";
    IR += R"ir(
run:
  invoke void @work(i32 1) to label %end unwind label %first
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %first
done:
  ret i32 4
escape:
  invoke void @llvm.seh.try.end() to label %other unwind label %first
other:
  invoke void @llvm.seh.try.begin() to label %fatal unwind label %last
fatal:
  invoke void @halt() to label %dead unwind label %last
dead:
  unreachable
first:
  %a = cleanuppad within none []
  %f = getelementptr i8, ptr %frame, i64 8
  call void @ended(i8 1, ptr %f) [ "funclet"(token %a) ]
  cleanupret from %a unwind to caller
last:
  %b = cleanuppad within none []
)ir";
    if (P == Path::Extra)
      IR += "  call void @work(i32 3) [ \"funclet\"(token %b) ]\n";
    IR += "  %g = getelementptr i8, ptr %frame, i64 ";
    IR += P == Path::Address ? "16\n" : "8\n";
    IR += P == Path::Other ? "  call void @different" : "  call void @ended";
    IR += R"ir((i8 1, ptr %g) [ "funclet"(token %b) ]
  cleanupret from %b unwind to caller
}
)ir";
    const auto Text = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(Text.empty());
    EXPECT_EQ(jumpIntoATry(Text), "") << Text;
    EXPECT_EQ(countOf(Text, "halt();"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "__builtin_unreachable();"), 1u) << Text;
    const bool Guard = P == Path::Take || P == Path::Skip;
    EXPECT_EQ(countOf(Text, "} __finally {"), Guard ? 1u : 2u) << Text;
    EXPECT_EQ(countOf(Text, "ended("), Guard || P == Path::Other ? 1u : 2u)
        << Text;
    EXPECT_EQ(Text.find("halt();") < Text.find("work(1);"), Guard) << Text;
    if (Guard) {
      EXPECT_EQ(countOf(Text, "goto "), 0u) << Text;
      EXPECT_LT(Text.find("__builtin_unreachable();"),
                Text.find("neverd_seh_normal = 1;"))
          << Text;
    }
  }
}

TEST(SEHSharedTryLayout, AProtectedNoReturnCallEndsItsOwnPath) {
  for (bool Shared : {false, true}) {
    const std::string Name = Shared ? "halt_shared" : "halt_private";
    std::string Body =
        "declare void @stop() noreturn\ndefine void @" + Name +
        R"ir((i1 %run, i1 %other) personality ptr @__C_specific_handler {
entry:
  br i1 %run, label %begin, label %panic
begin:
  invoke void @llvm.seh.try.begin() to label %step unwind label %clean
step:
  invoke void @work(i32 1) to label %end unwind label %clean
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %clean
done:
  ret void
clean:
  %normal = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %normal) ]
  cleanupret from %normal unwind to caller
panic:
  invoke void @llvm.seh.try.begin() to label %head unwind label %pad
head:
)ir";
    Body += Shared ? "  br i1 %other, label %call, label %dead\n"
                   : "  br label %call\n";
    Body += R"ir(
call:
  invoke void @stop() to label %dead unwind label %pad
dead:
  unreachable
pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir";
    const auto Text = printedFunction(Body.c_str(), Name);
    ASSERT_FALSE(Text.empty());
    EXPECT_EQ(jumpIntoATry(Text), "") << Text;
    EXPECT_EQ(countOf(Text, "stop();"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "__builtin_unreachable();"), Shared ? 2u : 1u)
        << Text;
    EXPECT_EQ(countOf(Text, "} __finally {"), 2u) << Text;
    const size_t Stop = Text.find("stop();");
    EXPECT_LT(Text.find("__builtin_unreachable();", Stop),
              Text.find("} __finally {", Stop))
        << Text;
    EXPECT_EQ(Text.find("neverd_seh_normal = 1;", Stop), std::string::npos)
        << Text;
  }
}

// A `__finally` scope with a loop and a return inside it.  The jump back to
// the scope's first block leaves the try, whose label stands before it, and
// so do the return and the jump past the scope's end: each says first that
// it is no exception.  A jump on to the next block of the try says nothing,
// and that block clears nothing.
TEST(SEHSharedTryLayout, TheNormalExitFlagIsSetAndClearedWhereATryIsLeft) {
  const std::string Function = printedFunction(R"ir(
define i32 @looped(i1 %again, i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %head unwind label %pad
head:
  invoke void @work(i32 1) to label %tail unwind label %pad
tail:
  invoke void @work(i32 2) to label %tail.next unwind label %pad
tail.next:
  br i1 %again, label %head, label %check
check:
  br i1 %early, label %leave, label %end
leave:
  ret i32 1
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 0
pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir",
                                               "looped");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "} __finally {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "if (!neverd_seh_normal) {"), 1u) << Function;

  const llvm::StringRef Head = blockAt(Function, "L_head");
  ASSERT_FALSE(Head.empty()) << Function;
  // Both calls precede the retry, with no transfers or writes to the
  // exit flag between them. Only the entry clears it.
  EXPECT_TRUE(
      Head.starts_with("L_head:\n    neverd_seh_normal = 0;\n    __try {\n"))
      << Head.str();
  const size_t Retry = Head.find("if (again)");
  ASSERT_NE(Retry, llvm::StringRef::npos) << Head.str();
  const auto Calls = Head.take_front(Retry);
  EXPECT_TRUE(Calls.contains("work(1);\n        work(2);")) << Head.str();
  EXPECT_EQ(countOf(Calls, "neverd_seh_normal"), 1u) << Calls.str();
  // Back to the first block: out of the try.
  EXPECT_NE(Function.find("neverd_seh_normal = 1;\n            goto L_head;"),
            std::string::npos)
      << Function;
  // Both forward edges stay inside the try. Drop the retry's else
  // arm and invert the return test; the exit flag belongs to the other
  // edge, not to the test or to the fallthrough.
  EXPECT_EQ(Function.find("L_check"), std::string::npos) << Function;
  EXPECT_EQ(Function.find("L_leave"), std::string::npos) << Function;
  EXPECT_NE(Head.find("if (!(early)) {\n            neverd_seh_normal = 1;\n"
                      "            __leave;"),
            llvm::StringRef::npos)
      << Head.str();
  EXPECT_NE(Function.find("neverd_seh_normal = 1;\n        return 1;"),
            std::string::npos)
      << Function;
  EXPECT_NE(Function.find("neverd_seh_normal = 1;\n            __leave;"),
            std::string::npos)
      << Function;
  EXPECT_EQ(countOf(Function, "neverd_seh_normal = 0;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "neverd_seh_normal = 1;"), 3u) << Function;
  EXPECT_EQ(countOf(Function, "__leave;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "L_done"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "goto "), 1u) << Function;
}

TEST(SEHSharedTryLayout, OneSearchKeepsItsProbeAndItsBackEdgeInTheTry) {
  enum class Shape {
    Search,
    IntoProbe,
    IntoStep,
    PrivateEnd,
    EdgeCopy,
    EarlyFinish,
    EarlyCopy,
    EarlyEntry,
    EarlySingle
  };
  for (Shape Path : {Shape::Search, Shape::IntoProbe, Shape::IntoStep,
                     Shape::PrivateEnd, Shape::EdgeCopy, Shape::EarlyFinish,
                     Shape::EarlyCopy, Shape::EarlyEntry, Shape::EarlySingle}) {
    const bool FinishFirst =
        Path == Shape::EarlyFinish || Path == Shape::EarlyCopy ||
        Path == Shape::EarlyEntry || Path == Shape::EarlySingle;
    const bool EdgeCopy = Path == Shape::EdgeCopy || Path == Shape::EarlyCopy;
    for (bool Skip : {false, true}) {
      const std::string Name = std::string("search_") +
                               std::to_string(static_cast<int>(Path)) +
                               (Skip ? "_next" : "_probe");
      SCOPED_TRACE(Name);
      // The shared early failure is a literal return. With a private
      // end, this arm needs an assignment and a separate try exit.
      const auto *First = Path == Shape::PrivateEnd
                              ? "br label %start"
                              : "br i1 %bad, label %reject, label %start";
      const auto *Start =
          Path == Shape::EarlyEntry  ? "br i1 %side, label %hit, label %head"
          : Path == Shape::IntoProbe ? "br i1 %side, label %probe, label %head"
          : Path == Shape::IntoStep  ? "br i1 %side, label %step, label %head"
                                     : "br label %head";
      const std::string Finish = Path == Shape::EarlySingle ? R"ir(hit:
  call void @work(i32 3)
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
)ir"
                                                            : R"ir(hit:
  invoke void @work(i32 3) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
)ir";
      const std::string IR =
          std::string(R"ir(
define i32 @)ir") +
          Name +
          R"ir((ptr %p, ptr %q, ptr %r, i1 %side, i1 %bad) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %check unwind label %pad
check:
  )ir" + First +
          R"ir(
start:
  )ir" + Start +
          R"ir(
head:
  %i = phi i32 [ 1, %start ], [ %next, %step ]
  %a = load volatile i32, ptr %p
  %take = icmp eq i32 %a, %i
  br i1 %take, )ir" +
          (Skip ? "label %step, label %probe" : "label %probe, label %step") +
          R"ir(
probe:
  %b = load volatile i32, ptr %q
  %ok = icmp ne i32 %b, 0
  br i1 %ok, )ir" +
          (Skip ? "label %hit, label %step" : "label %step, label %hit") + R"ir(
)ir" + (FinishFirst ? Finish : "") +
          R"ir(step:
  )ir" + (EdgeCopy ? "%delta = phi i32 [3, %head], [7, %probe]" : "") +
          R"ir(
  %n = load volatile i32, ptr %r
  %next = add i32 %n, )ir" +
          (EdgeCopy ? "%delta" : "1") + R"ir(
  %empty = icmp eq i32 %next, 0
  br i1 %empty, )ir" +
          (Skip ? "label %head, label %reject" : "label %reject, label %head") +
          R"ir(
)ir" + (FinishFirst ? "" : Finish) +
          R"ir(reject:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
handler:
  br label %done
done:
  %value = phi i32 [ 0, %reject ], [ 1, )ir" +
          (Path == Shape::EarlySingle ? "%hit" : "%end") +
          R"ir( ], [ 0, %handler ]
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
      const auto Printed = printedFunction(IR.c_str(), Name);
      ASSERT_FALSE(Printed.empty());
      EXPECT_EQ(countOf(Printed, "__try {"), 1u) << Printed;
      EXPECT_EQ(jumpIntoATry(Printed), "") << Printed;
      EXPECT_EQ(countOf(Printed, "volatile"), 3u) << Printed;
      EXPECT_EQ(countOf(Printed, "work(3);"), 1u) << Printed;
      EXPECT_LT(Printed.find("work(3);"), Printed.find("} __except ("))
          << Printed;
      if (Path != Shape::Search && Path != Shape::EarlyFinish &&
          Path != Shape::EarlySingle) {
        const auto *Kept = Path == Shape::EarlyEntry   ? "L_hit:"
                           : Path == Shape::IntoProbe  ? "L_probe:"
                           : Path == Shape::PrivateEnd ? "__leave;"
                                                       : "L_step:";
        EXPECT_NE(Printed.find(Kept), std::string::npos) << Printed;
        if (EdgeCopy) {
          EXPECT_EQ(countOf(Printed, " = 3;"), 1u) << Printed;
          EXPECT_EQ(countOf(Printed, " = 7;"), 1u) << Printed;
        }
        EXPECT_EQ(countOf(Printed, "while ("), 0u) << Printed;
      } else {
        EXPECT_EQ(countOf(Printed, "goto "), 0u) << Printed;
        EXPECT_EQ(countOf(Printed, "while (1) {"), 1u) << Printed;
        EXPECT_EQ(countOf(Printed, ") break;"), 1u) << Printed;
        EXPECT_LT(Printed.find("while (1) {"), Printed.find("volatile"))
            << Printed;
        EXPECT_LT(Printed.find("break;"), Printed.rfind("volatile")) << Printed;
        const auto Reject =
            Printed.find("return 0;", Printed.rfind("volatile"));
        const auto Work = Printed.find("work(3);");
        EXPECT_LT(Reject, Work) << Printed;
        if (Reject == std::string::npos || Work == std::string::npos ||
            Reject >= Work)
          continue;
        const auto Retry = Printed.substr(Reject, Work - Reject);
        EXPECT_EQ(countOf(Retry, " = "), 1u) << Printed;
        EXPECT_EQ(countOf(Retry, "} else {"), 0u) << Printed;
        EXPECT_EQ(Retry.find("return 0;\n            }\n            "), 0u)
            << Printed;
      }
    }
  }
}

// Two ends of one protected range exercise the shared-scope writer.
// The optional action starts after the try and has its own effects.
TEST(SEHSharedTryLayout, OnlyAPrivateActionCanGoInsideItsGuard) {
  for (bool Shared : {false, true}) {
    for (bool Skip : {false, true}) {
      SCOPED_TRACE(Shared);
      SCOPED_TRACE(Skip);
      const std::string Name = std::string(Shared ? "entered_" : "single_") +
                               (Skip ? "skip" : "take");
      const std::string IR =
          std::string(R"ir(
define i32 @)ir") +
          Name +
          R"ir((i1 %cond, i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %first unwind label %pad
first:
  br i1 %early, label %fast, label %later
later:
  invoke void @work(i32 5) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %check unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %check unwind label %pad
check:
  call void @work(i32 2)
  br i1 %cond, )ir" +
          (Skip ? "label %finish, label %action"
                : "label %action, label %finish") +
          R"ir(
action:
  call void @work(i32 3)
  br label %finish
finish:
  call void @work(i32 4)
  ret i32 0
handler:
  )ir" + (Shared ? "br label %action" : "ret i32 1") +
          R"ir(
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
      const auto Printed = printedFunction(IR.c_str(), Name);
      ASSERT_FALSE(Printed.empty());
      EXPECT_EQ(jumpIntoATry(Printed), "") << Printed;
      EXPECT_EQ(countOf(Printed, "__try {"), 1u) << Printed;
      EXPECT_LT(Printed.find("work(5);"), Printed.find("} __except ("))
          << Printed;
      EXPECT_LT(Printed.find("} __except ("), Printed.find("work(2);"))
          << Printed;
      EXPECT_EQ(countOf(Printed, "work(3);"), 1u) << Printed;
      EXPECT_EQ(countOf(Printed, "work(4);"), 1u) << Printed;
      if (Shared) {
        EXPECT_NE(Printed.find("goto L_action;"), std::string::npos) << Printed;
        EXPECT_NE(Printed.find("L_action:"), std::string::npos) << Printed;
      } else {
        EXPECT_EQ(countOf(Printed, "goto L_finish;"), 0u) << Printed;
        EXPECT_EQ(Printed.find("L_action:"), std::string::npos) << Printed;
        const auto Test = Printed.find(Skip ? "if (!(cond)) {" : "if (cond) {");
        EXPECT_LT(Printed.find("work(2);"), Test) << Printed;
        EXPECT_LT(Test, Printed.find("work(3);")) << Printed;
        EXPECT_LT(Printed.find("work(3);"),
                  Printed.find("}\n    work(4);", Test))
            << Printed;
        EXPECT_NE(Printed.find("}\n    work(4);", Test), std::string::npos)
            << Printed;
      }
    }
  }
}

TEST(SEHSharedTryLayout, APrivateHandlerCanReturnItsChoice) {
  const std::string Function = printedFunction(R"ir(
declare void @llvm.sideeffect()
define i32 @private_choice(i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %early, label %fast, label %later
later:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
handler:
  br label %done
resume:
  call void @work(i32 3)
  br label %done
done:
  %value = phi i32 [ 8, %resume ], [ 7, %handler ]
  call void @llvm.sideeffect()
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "private_choice");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "goto "), 0u) << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "__leave;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "return 7;"), 1u) << Function;
  EXPECT_LT(Function.find("} __except ("), Function.find("return 7;"))
      << Function;
  EXPECT_LT(Function.find("return 7;"), Function.find("work(3);")) << Function;
  EXPECT_LT(Function.find("work(3);"), Function.find(" = 8;")) << Function;
  EXPECT_LT(Function.find(" = 8;"), Function.find("return value")) << Function;
}

TEST(SEHSharedTryLayout, AnEntryAndACatchCanReturnDifferentChoices) {
  for (bool Work : {false, true}) {
    SCOPED_TRACE(Work);
    const std::string Name = Work ? "joined_work" : "separate_choices";
    const std::string IR =
        std::string(R"ir(
declare void @llvm.sideeffect()
define i32 @)ir") +
        Name +
        R"ir((i1 %early, i1 %skip) personality ptr @__C_specific_handler {
entry:
  br i1 %skip, label %done, label %begin
begin:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %early, label %fast, label %later
later:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
handler:
  br label %done
resume:
  call void @work(i32 3)
  br label %done
done:
  %value = phi i32 [ 8, %resume ], [ 7, %handler ], [ 3, %entry ]
)ir" + (Work ? "  call void @work(i32 6)" : "  call void @llvm.sideeffect()") +
        R"ir(
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
    const auto Function = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(Function.empty());
    EXPECT_EQ(jumpIntoATry(Function), "") << Function;
    if (Work) {

      continue;
    }
    EXPECT_EQ(countOf(Function, "goto "), 0u) << Function;
    EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
    EXPECT_EQ(countOf(Function, "__leave;"), 1u) << Function;
    EXPECT_EQ(countOf(Function, "return 7;"), 1u) << Function;
    EXPECT_EQ(countOf(Function, "return 3;"), 1u) << Function;
    EXPECT_LT(Function.find("return 3;"), Function.find("__try {")) << Function;
    EXPECT_LT(Function.find("} __except ("), Function.find("return 7;"))
        << Function;
    EXPECT_LT(Function.find("return 7;"), Function.find("work(3);"))
        << Function;
    EXPECT_LT(Function.find("work(3);"), Function.find(" = 8;")) << Function;
    EXPECT_LT(Function.find(" = 8;"), Function.find("return value"))
        << Function;
  }
}

TEST(SEHSharedTryLayout, AnEarlyReturnDoesNotLeaveAJumpBackPastTheTry) {
  const std::string Function = printedFunction(R"ir(
define i32 @early_return(i1 %run, i1 %early, i32 %input) personality ptr @__C_specific_handler {
entry:
  br i1 %run, label %begin, label %done
done:
  %value = phi i32 [ 3, %entry ], [ %input, %resume ]
  ret i32 %value
begin:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %early, label %fast, label %later
later:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
resume:
  call void @work(i32 3)
  br label %done
handler:
  ret i32 4
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "early_return");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "goto L_done;"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "goto L_begin;"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "return 3;"), 1u) << Function;
  EXPECT_LT(Function.find("return 3;"), Function.find("__try {")) << Function;
  EXPECT_LT(Function.find("work(3);"), Function.find("return value"))
      << Function;
  EXPECT_EQ(countOf(Function, "return value"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "return 4;"), 1u) << Function;
}

TEST(SEHSharedTryLayout, ASplitEdgeCanAlsoPrecedeTheCommonReturn) {
  const std::string Function = printedFunction(R"ir(
declare void @llvm.sideeffect()
define i32 @split_entry(i1 %run, i1 %early, i32 %input) personality ptr @__C_specific_handler {
entry:
  br i1 %run, label %begin, label %edge
edge:
  call void @llvm.sideeffect()
  br label %done
done:
  %value = phi i32 [ 3, %edge ], [ %input, %resume ]
  ret i32 %value
begin:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %early, label %fast, label %later
later:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
resume:
  call void @work(i32 3)
  br label %done
handler:
  ret i32 4
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "split_entry");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "L_edge"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "goto L_done;"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "goto L_begin;"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "return 3;"), 1u) << Function;
  EXPECT_LT(Function.find("return 3;"), Function.find("__try {")) << Function;
  EXPECT_LT(Function.find("work(3);"), Function.find("return value"))
      << Function;
  EXPECT_EQ(countOf(Function, "return value"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "return 4;"), 1u) << Function;
}

TEST(SEHSharedTryLayout, AReturnWithWorkMustStayShared) {
  const std::string Function = printedFunction(R"ir(
define i32 @work_before_return(i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %early, label %fast, label %later
later:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
handler:
  br label %done
resume:
  call void @work(i32 3)
  br label %done
done:
  %value = phi i32 [ 8, %resume ], [ 7, %handler ]
  call void @work(i32 6)
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "work_before_return");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "return 7;"), 0u) << Function;
  EXPECT_EQ(countOf(Function, " = 7;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, " = 8;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "work(6);"), 1u) << Function;
  EXPECT_LT(Function.find("work(3);"), Function.find("work(6);")) << Function;
  EXPECT_LT(Function.find("work(6);"), Function.find("return value"))
      << Function;
}

TEST(SEHSharedTryLayout, AnEdgeBlockCanReturnALiteralOnlyForItsOwnArm) {
  for (bool Shared : {false, true}) {
    SCOPED_TRACE(Shared);
    const std::string Name = Shared ? "shared_stop" : "edge_literal";
    const std::string IR =
        std::string(R"ir(
declare void @llvm.sideeffect()
define i32 @)ir") +
        Name +
        R"ir((i1 %skip, i1 %early) personality ptr @__C_specific_handler {
entry:
  br i1 %skip, label %stop, label %begin
stop:
  call void @llvm.sideeffect()
  br label %done
begin:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %early, label %fast, label %later
later:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %resume unwind label %pad
resume:
  call void @work(i32 3)
  br label %done
done:
  %value = phi i32 [ 7, %stop ], [ 5, %resume ]
  ret i32 %value
handler:
)ir" + (Shared ? "  br label %stop\n" : "  ret i32 4\n") +
        R"ir(
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
    const std::string Function = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(Function.empty());
    EXPECT_EQ(jumpIntoATry(Function), "") << Function;
    EXPECT_EQ(countOf(Function, "return 7;"), 1u) << Function;
    EXPECT_EQ(countOf(Function, "return value"), 1u) << Function;
    EXPECT_EQ(countOf(Function, "goto L_done;"), 0u) << Function;
    EXPECT_LT(Function.find("work(3);"), Function.find("return value"))
        << Function;
    EXPECT_LT(Function.find("return 7;"), Function.find("__try {")) << Function;
    if (Shared) {
      EXPECT_LT(Function.find("L_stop:"), Function.find("return 7;"))
          << Function;
      EXPECT_NE(Function.find("goto L_stop;"), std::string::npos) << Function;
    } else {
      EXPECT_EQ(countOf(Function, "goto "), 1u) << Function;
      EXPECT_EQ(countOf(Function, "goto L_stop;"), 0u) << Function;
      EXPECT_EQ(countOf(Function, "return 4;"), 1u) << Function;
    }
  }
}

TEST(SEHSharedTryLayout, TwoPostTryGuardsCanSkipTheSameWork) {
  enum class Entry { Direct, Shared, Longer, Separate };
  for (Entry Via :
       {Entry::Direct, Entry::Shared, Entry::Longer, Entry::Separate}) {
    for (bool Take : {false, true}) {
      for (bool Run : {false, true}) {
        const auto Name = "after_guards_" +
                          std::to_string(static_cast<int>(Via)) + "_" +
                          std::to_string(Take) + "_" + std::to_string(Run);
        SCOPED_TRACE(Name);
        const auto IR =
            std::string(R"ir(
define i32 @)ir") +
            Name +
            R"ir((i1 %late, i1 %pre, i1 %ready, i1 %more) personality ptr @__C_specific_handler {
entry:
  br i1 %late, label %second, label %first
first:
  invoke void @llvm.seh.try.begin() to label %early unwind label %pad
second:
  invoke void @llvm.seh.try.begin() to label %guard unwind label %pad
early:
  invoke void @work(i32 8) to label %guard unwind label %pad
guard:
  invoke void @work(i32 1) to label %stop unwind label %pad
stop:
  invoke void @llvm.seh.try.end() to label %start unwind label %pad
start:
  )ir" +
            (Via == Entry::Direct   ? "br label %check"
             : Via == Entry::Shared ? "br i1 %pre, label %probe, label %check"
             : Via == Entry::Separate
                 ? "br i1 %pre, label %aside, label %check"
                 : "br i1 %pre, label %done, label %check") +
            R"ir(
check:
  br i1 %ready, )ir" +
            (Take ? "label %probe, label %done" : "label %done, label %probe") +
            R"ir(
probe:
  call void @work(i32 2)
  br i1 %more, )ir" +
            (Run ? "label %action, label %done"
                 : "label %done, label %action") +
            R"ir(
action:
  call void @work(i32 3)
  br label %done
)ir" +
            (Via == Entry::Separate ? R"ir(
aside:
  call void @work(i32 5)
  ret i32 7
)ir"
                                    : "") +
            R"ir(
done:
  call void @work(i32 4)
  ret i32 5
handler:
  ret i32 6
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
        const auto Text = printedFunction(IR.c_str(), Name);
        EXPECT_EQ(jumpIntoATry(Text), "") << Text;
        EXPECT_EQ(countOf(Text, "__try {"), 2u) << Text;
        EXPECT_EQ(countOf(Text, "__except ("), 2u) << Text;
        for (int N = 1; N <= 4; ++N)
          EXPECT_EQ(countOf(Text, "work(" + std::to_string(N) + ");"), 1u)
              << Text;
        EXPECT_LT(Text.find("work(1);"), Text.rfind("} __except (")) << Text;
        EXPECT_LT(Text.rfind("} __except ("), Text.find("work(2);")) << Text;
        EXPECT_LT(Text.find("work(2);"), Text.find("work(3);")) << Text;
        EXPECT_LT(Text.find("work(3);"), Text.find("work(4);")) << Text;
        if (Via == Entry::Shared) {
          EXPECT_NE(Text.find("goto L_probe;"), std::string::npos) << Text;
          EXPECT_NE(Text.find("L_probe:"), std::string::npos) << Text;
          continue;
        }
        const auto Ready = Text.find(Take ? "if (ready) {" : "if (!(ready)) {");
        const auto More = Text.find(Run ? "if (more) {" : "if (!(more)) {");
        EXPECT_LT(Ready, Text.find("work(2);")) << Text;
        EXPECT_LT(Text.find("work(2);"), More) << Text;
        EXPECT_LT(More, Text.find("work(3);")) << Text;
        const bool NeedsJump = Via == Entry::Longer || Via == Entry::Separate;
        if (Via == Entry::Separate) {
          EXPECT_EQ(countOf(Text, "work(5);"), 1u) << Text;
          EXPECT_NE(Text.find("goto L_aside;"), std::string::npos) << Text;
          EXPECT_LT(Text.find("work(3);"), Text.find("goto L_done;")) << Text;
          EXPECT_LT(Text.find("goto L_done;"), Text.find("L_aside:")) << Text;
          EXPECT_LT(Text.find("L_aside:"), Text.find("work(5);")) << Text;
          EXPECT_LT(Text.find("work(5);"), Text.find("L_done:")) << Text;
        }
        EXPECT_EQ(countOf(Text, "goto L_done;"), NeedsJump ? 1u : 0u) << Text;
        EXPECT_EQ(countOf(Text, "L_done:"), NeedsJump ? 1u : 0u) << Text;
      }
    }
  }
}

TEST(SEHSharedTryLayout, RepeatedFailureCanLeaveBeforeTheNormalPath) {
  enum class Exit { Return, Edge, Other, Normal };
  for (const auto Kind :
       {Exit::Return, Exit::Edge, Exit::Other, Exit::Normal}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    const std::string Name =
        "checked_path_" + std::to_string(static_cast<int>(Kind));
    const std::string IR =
        "define i32 @" + Name +
        R"ir((i1 %bad, i1 %late) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %bad, label %fast, label %b
b:
  invoke void @work(i32 2) to label %check unwind label %pad
check:
  br i1 %late, label %skip, label %c
c:
  invoke void @work(i32 3) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %proceed unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %reject unwind label %pad
skip:
  invoke void @llvm.seh.try.end() to label %)ir" +
        (Kind == Exit::Normal ? "proceed" : "reject") + R"ir( unwind label %pad
proceed:
  call void @work(i32 4)
  br label %done
reject:
  call void @work(i32 5)
)ir" +
        (Kind == Exit::Other  ? "  br label %done\n"
         : Kind == Exit::Edge ? "  br label %finish\nfinish:\n  ret i32 7\n"
                              : "  ret i32 7\n") +
        R"ir(
done:
  call void @work(i32 6)
  ret i32 8
pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir";
    const auto Text = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(Text.empty());
    EXPECT_EQ(jumpIntoATry(Text), "") << Text;
    EXPECT_EQ(countOf(Text, "__try {"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "} __finally {"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "neverd_seh_normal = 0;"), 1u) << Text;
    EXPECT_EQ(countOf(Text, "neverd_seh_normal = 1;"), 3u) << Text;
    for (int I = 1; I <= 6; ++I)
      EXPECT_EQ(countOf(Text, "work(" + std::to_string(I) + ");"), 1u) << Text;
    const auto Accept = Text.find("work(4);"), Fail = Text.find("work(5);");
    EXPECT_LT(Text.find("} __finally {"), Accept) << Text;
    EXPECT_LT(Text.find("} __finally {"), Fail) << Text;
    if (Kind == Exit::Return || Kind == Exit::Edge) {
      EXPECT_EQ(countOf(Text, "goto "), 1u) << Text;
      EXPECT_EQ(countOf(Text, "goto L_proceed;"), 1u) << Text;
      EXPECT_EQ(countOf(Text, "L_reject"), 0u) << Text;
      EXPECT_EQ(countOf(Text, "L_done"), 0u) << Text;
      EXPECT_EQ(countOf(Text, "__leave;"), 2u) << Text;
      EXPECT_LT(Text.find("__leave;"), Text.find("work(2);")) << Text;
      EXPECT_LT(Text.rfind("__leave;"), Text.find("work(3);")) << Text;
      EXPECT_LT(Text.rfind("neverd_seh_normal = 1;"),
                Text.find("goto L_proceed;"))
          << Text;
      EXPECT_LT(Text.find("goto L_proceed;"), Text.find("} __finally {"))
          << Text;
      EXPECT_LT(Fail, Text.find("return 7;")) << Text;
      EXPECT_LT(Text.find("return 7;"), Text.find("L_proceed:")) << Text;
      EXPECT_LT(Text.find("L_proceed:"), Accept) << Text;
    } else {
      EXPECT_EQ(countOf(Text, "goto L_proceed;"), 0u) << Text;
      EXPECT_LT(Accept, Fail) << Text;
    }
    EXPECT_LT(Accept, Text.find("work(6);")) << Text;
    EXPECT_LT(Text.find("work(6);"), Text.find("return 8;")) << Text;
  }
}

TEST(SEHSharedTryLayout, OnlyTheLastTryCanLeaveToTheFollowingReturn) {
  // The first checks want to reject. Every other exit proceeds.
  // A second entrance splits the try, even though both use %pad.
  auto Check = [](int Errors, int Successes, int Side, bool Local,
                  bool Reverse = false) {
    const std::string Name = (Reverse ? "reverse_"
                              : Local ? "literal_"
                                      : "branch_") +
                             std::to_string(Errors) + "_" +
                             std::to_string(Successes) + "_" +
                             std::to_string(Side);
    SCOPED_TRACE(Name);
    const int Calls = Errors + Successes;
    std::string IR = "define i32 @" + Name + "(i1 %x0";
    for (int I = 1; I + 1 < Calls; ++I)
      IR += ", i1 %x" + std::to_string(I);
    if (Side)
      IR += ", i1 %later";
    IR += ") personality ptr @__C_specific_handler {\n";
    auto Invoke = [](std::string Block, std::string Call, std::string Next) {
      return Block + ":\n  invoke void @" + Call + " to label %" + Next +
             " unwind label %pad\n";
    };
    if (Side) {
      IR += "entry:\n  br i1 %later, label %begin.late, label %begin.first\n";
      IR += Invoke("begin.first", "llvm.seh.try.begin()", "a0");
      IR += Invoke("begin.late", "llvm.seh.try.begin()",
                   "a" + std::to_string(Side));
    } else {
      IR += Invoke("entry", "llvm.seh.try.begin()", "a0");
    }
    std::string Exits;
    for (int I = 0; I < Calls; ++I) {
      const auto Id = std::to_string(I);
      const auto Next = std::to_string(I + 1);
      IR += Invoke("a" + Id, "work(i32 " + Next + ")",
                   I + 1 == Calls ? "end" : "test" + Id);
      if (I + 1 == Calls)
        break;
      std::string Take = "halt" + Id;
      std::string Skip = "a" + Next;
      if (Reverse)
        std::swap(Take, Skip);
      IR += "test" + Id + ":\n  br i1 %x" + Id + ", label %" + Take +
            ", label %" + Skip + "\n";
      Exits += Invoke("halt" + Id, "llvm.seh.try.end()",
                      I < Errors ? "reject" : "proceed");
    }
    IR += Invoke("end", "llvm.seh.try.end()", "proceed") + Exits;
    // The normal edge either skips the rejection or returns its
    // own literal through a PHI, after the same pair of calls.
    IR += R"ir(proceed:
  call void @work(i32 11)
)ir";
    if (Local)
      IR += R"ir(  br label %accept
accept:
  call void @work(i32 13)
  br label %done
reject:
  call void @work(i32 12)
  br label %done
done:
  %answer = phi i32 [ 8, %accept ], [ 7, %reject ]
  ret i32 %answer
)ir";
    else
      IR += R"ir(  br label %done
reject:
  call void @work(i32 12)
  ret i32 7
done:
  call void @work(i32 13)
  ret i32 8
)ir";
    IR += R"ir(pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir";
    const auto Text = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(Text.empty());
    EXPECT_EQ(jumpIntoATry(Text), "") << Text;
    EXPECT_EQ(countOf(Text, "__try {"), Side ? 2u : 1u) << Text;
    EXPECT_EQ(countOf(Text, "} __finally {"), Side ? 2u : 1u) << Text;
    for (const char *Step : {"work(0xB);", "work(0xC);", "work(0xD);"})
      EXPECT_EQ(countOf(Text, Step), 1u) << Text;
    // At a side entry the preceding guard reaches a closing brace.
    // Only the other arm has to jump; each marks its normal edge.
    if (Side) {
      EXPECT_EQ(Text.find("__leave;\n        }\n    } __finally {"),
                std::string::npos)
          << Text;
      EXPECT_LT(
          Text.find("goto L_reject;"),
          Text.find("}\n        neverd_seh_normal = 1;\n    } __finally {"))
          << Text;
      EXPECT_NE(
          Text.find("}\n        neverd_seh_normal = 1;\n    } __finally {"),
          std::string::npos)
          << Text;
    }
    const bool RejectFirst = Errors - Side > Successes;
    EXPECT_EQ(countOf(Text, "goto L_proceed;"),
              RejectFirst ? static_cast<size_t>(Successes) : 0u)
        << Text;
    EXPECT_EQ(countOf(Text, "goto L_reject;"),
              static_cast<size_t>(RejectFirst ? Side : Errors))
        << Text;
    EXPECT_EQ(Text.find("work(0xC);") < Text.find("work(0xB);"), RejectFirst)
        << Text;
  };
  for (int Errors : {2, 3, 4})
    for (int Successes : {1, 2, 3})
      for (int Side : {0, 1, Errors})
        for (bool Local : {false, true})
          Check(Errors, Successes, Side, Local);
  // The bare normal fallthrough also occurs in the true arm.
  Check(3, 1, 1, true, true);
  Check(2, 2, 1, true, true);
}

TEST(SEHSharedTryLayout, APrivatePathCanLeaveFromInsideItsGuard) {
  for (bool Shared : {false, true}) {
    for (bool Skip : {false, true}) {
      SCOPED_TRACE(Shared);
      SCOPED_TRACE(Skip);
      const auto Name =
          std::string(Shared ? "shared_prefix_" : "private_prefix_") +
          (Skip ? "skip" : "take");
      const auto IR =
          std::string(R"ir(
define i32 @)ir") +
          Name +
          R"ir((i1 %side, i1 %choice) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %head unwind label %pad
head:
  invoke void @work(i32 1) to label %first unwind label %pad
first:
  )ir" +
          (Shared ? "br i1 %side, label %inside, label %check"
                  : "br label %check") +
          R"ir(
check:
  br i1 %choice, )ir" +
          (Skip ? "label %later, label %action"
                : "label %action, label %later") +
          R"ir(
action:
  invoke void @work(i32 2) to label %inside unwind label %pad
inside:
  invoke void @work(i32 3) to label %fast unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
later:
  invoke void @work(i32 4) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  %value = phi i32 [ 6, %fast ], [ 8, %end ]
  ret i32 %value
handler:
  ret i32 7
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir";
      const auto Text = printedFunction(IR.c_str(), Name);
      EXPECT_EQ(jumpIntoATry(Text), "") << Text;
      EXPECT_EQ(countOf(Text, "__try {"), 1u) << Text;
      EXPECT_EQ(countOf(Text, "__leave;"), 1u) << Text;
      EXPECT_EQ(countOf(Text, "work(2);"), 1u) << Text;
      EXPECT_EQ(countOf(Text, "work(3);"), 1u) << Text;
      EXPECT_EQ(countOf(Text, "work(4);"), 1u) << Text;
      EXPECT_LT(Text.find("work(3);"), Text.find(" = 6;")) << Text;
      EXPECT_LT(Text.find(" = 6;"), Text.find("__leave;")) << Text;
      EXPECT_LT(Text.find("work(4);"), Text.find(" = 8;")) << Text;
      EXPECT_LT(Text.find(" = 8;"), Text.find("} __except (")) << Text;
      if (Shared) {
        EXPECT_NE(Text.find("goto L_inside;"), std::string::npos) << Text;
        EXPECT_NE(Text.find("L_inside:"), std::string::npos) << Text;
        EXPECT_NE(Text.find("goto L_later;"), std::string::npos) << Text;
        continue;
      }
      EXPECT_EQ(Text.find("goto L_later;"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("L_later:"), std::string::npos) << Text;
      const auto Test = Text.find(Skip ? "if (!(choice)) {" : "if (choice) {");
      EXPECT_LT(Text.find("work(1);"), Test) << Text;
      EXPECT_LT(Test, Text.find("work(2);")) << Text;
      EXPECT_LT(Text.find("work(2);"), Text.find("work(3);")) << Text;
      EXPECT_NE(Text.find("__leave;\n        }\n        work(4);"),
                std::string::npos)
          << Text;
    }
  }
}

TEST(SEHSharedTryLayout, AnEarlyExitSharesTheNormalContinuation) {
  const std::string Function = printedFunction(R"ir(
define i32 @normal_leave(i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %early, label %fast, label %b
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
fast:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  %value = phi i32 [ 6, %fast ], [ 8, %end ]
  ret i32 %value
handler:
  ret i32 7
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "normal_leave");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "__leave;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "L_done"), 0u) << Function;
  EXPECT_LT(Function.find(" = 6;"), Function.find("__leave;")) << Function;
  EXPECT_LT(Function.find("__leave;"), Function.find("work(2);")) << Function;
  EXPECT_LT(Function.find("work(2);"), Function.find(" = 8;")) << Function;
  EXPECT_LT(Function.find(" = 8;"), Function.find("} __except (")) << Function;
  EXPECT_EQ(countOf(Function, "goto L_handler;"), 1u) << Function;
  EXPECT_LT(Function.find("} __except ("), Function.find("goto L_handler;"))
      << Function;
  EXPECT_LT(Function.find("goto L_handler;"), Function.find("return value"))
      << Function;
  EXPECT_LT(Function.find("return value"), Function.find("L_handler:"))
      << Function;
}

TEST(SEHSharedTryLayout, AnEarlyFailureCanReturnTheHandlersLiteral) {
  const std::string Function = printedFunction(R"ir(
define i32 @two_checks(i1 %x,i1 %y) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %test unwind label %pad
test:
  br i1 %x, label %reject, label %a
a:
  invoke void @work(i32 1) to label %again unwind label %pad
again:
  br i1 %y, label %reject, label %b
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
reject:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
handler:
  br label %done
done:
  %value = phi i32 [ 0, %reject ], [ 1, %end ], [ 0, %handler ]
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "two_checks");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "goto "), 0u) << Function;
  EXPECT_EQ(countOf(Function, "L_reject"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "work("), 2u) << Function;
  const auto First = Function.find("work(1)");
  const auto Second = Function.find("work(2)");
  ASSERT_NE(Second, std::string::npos) << Function;
  EXPECT_LT(Function.find("return 0;"), First) << Function;
  EXPECT_LT(Function.find("return 0;", First), Second) << Function;
  EXPECT_LT(Second, Function.find("} __except (")) << Function;
}

TEST(SEHSharedTryLayout, LastLiteralNeedsNoCopyAfterAllOtherEdgesReturned) {
  enum class Path { Literals, Entry, Argument, Work, Third, Live, Shared };
  for (auto P : {Path::Literals, Path::Entry, Path::Argument, Path::Work,
                 Path::Third, Path::Live, Path::Shared}) {
    const std::string Name =
        "last_return_" + std::to_string(static_cast<int>(P));
    SCOPED_TRACE(Name);
    const bool Early = P == Path::Entry || P == Path::Shared;
    const bool Handler = P == Path::Third || P == Path::Shared;
    std::string IR =
        "define i32 @" + Name +
        R"ir((i1 %take, i32 %n, i1 %early) personality ptr @__C_specific_handler {
entry:
)ir";
    if (Early)
      IR += R"ir(  br i1 %early, label %split, label %start
split:
  br label %done
start:
)ir";
    IR +=
        R"ir(  invoke void @llvm.seh.try.begin() to label %before unwind label %pad
before:
  invoke void @work(i32 0) to label %close unwind label %pad
close:
  invoke void @llvm.seh.try.end() to label %next unwind label %pad
next:
  call void @work(i32 8)
  invoke void @llvm.seh.try.begin() to label %act unwind label %pad
act:
  invoke void @work(i32 1) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %test unwind label %pad
handler:
  call void @work(i32 2)
)ir";
    IR += Handler ? "  br label %done\n" : "  ret i32 9\n";
    IR += R"ir(test:
  br i1 %take, label %first, label %last
first:
  call void @work(i32 5)
  br label %done
last:
  call void @work(i32 6)
  br label %done
done:
  %answer = phi i32 [ )ir";
    IR += P == Path::Live ? "%n" : "7";
    IR += ", %first ], [ ";
    IR += P == Path::Argument ? "%n" : "3";
    IR += ", %last ]";
    if (Early)
      IR += ", [ 11, %split ]";
    if (Handler)
      IR += ", [ 9, %handler ]";
    IR += "\n";
    if (P == Path::Work)
      IR += "  call void @work(i32 4)\n";
    IR += R"ir(  ret i32 %answer
pad:
  %s = catchswitch within none [label %catch] unwind to caller
catch:
  %c = catchpad within %s [ptr null]
  catchret from %c to label %handler
}
)ir";
    const auto C = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(C.empty());
    EXPECT_EQ(jumpIntoATry(C), "") << C;
    EXPECT_EQ(countOf(C, "work(1);"), 1u) << C;
    EXPECT_EQ(countOf(C, "work(2);"), 1u) << C;
    EXPECT_EQ(countOf(C, "work(5);"), 1u) << C;
    EXPECT_EQ(countOf(C, "work(6);"), 1u) << C;
    EXPECT_LT(C.find("work(1);"), C.rfind("} __except (")) << C;
    EXPECT_EQ(countOf(C, "work(0);"), 1u) << C;
    EXPECT_EQ(countOf(C, "work(8);"), 1u) << C;
    EXPECT_EQ(countOf(C, "return 0xB;"), Early ? 1u : 0u) << C;
    if (Early)
      EXPECT_LT(C.find("return 0xB;"), C.find("work(0);")) << C;
    if (P == Path::Literals || P == Path::Entry) {
      EXPECT_EQ(countOf(C, "return 7;"), 1u) << C;
      EXPECT_EQ(countOf(C, "return 3;"), 1u) << C;
      EXPECT_LT(C.find("work(5);"), C.find("return 7;")) << C;
      EXPECT_LT(C.find("work(6);"), C.find("return 3;")) << C;
      EXPECT_EQ(countOf(C, " = 3;"), 0u) << C;
    } else {
      EXPECT_EQ(countOf(C, "return 3;"), 0u) << C;
      EXPECT_LT(C.find("work(6);"), C.rfind("return ")) << C;
      if (P == Path::Work) {
        EXPECT_EQ(countOf(C, "work(4);"), 1u) << C;
        EXPECT_LT(C.find("work(6);"), C.find("work(4);")) << C;
        EXPECT_LT(C.find("work(4);"), C.rfind("return ")) << C;
      }
    }
  }
}

TEST(SEHSharedTryLayout, NormalLiteralCanSkipTheHandlerBeforeTheJoin) {
  enum class Path { Literal, Argument, Work, Single };
  for (auto P : {Path::Literal, Path::Argument, Path::Work, Path::Single}) {
    const std::string Name =
        "normal_literal_" + std::to_string(static_cast<int>(P));
    SCOPED_TRACE(Name);
    std::string IR = "define i32 @" + Name +
                     R"ir((i32 %n) personality ptr @__C_specific_handler {
entry:
)ir";
    if (P != Path::Single)
      IR +=
          R"ir(  invoke void @llvm.seh.try.begin() to label %early unwind label %first
early:
  invoke void @work(i32 0) to label %leave unwind label %first
leave:
  invoke void @llvm.seh.try.end() to label %next unwind label %first
next:
  call void @work(i32 5)
)ir";
    IR +=
        R"ir(  invoke void @llvm.seh.try.begin() to label %act unwind label %pad
act:
  invoke void @work(i32 1) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
handler:
  call void @work(i32 2)
  br label %done
done:
  %answer = phi i32 [ )ir";
    IR += P == Path::Argument ? "%n" : "3";
    IR += ", %end ], [ 7, %handler ]\n";
    if (P == Path::Work)
      IR += "  call void @work(i32 4)\n";
    IR += R"ir(  ret i32 %answer
pad:
  %s = catchswitch within none [label %catch] unwind to caller
catch:
  %c = catchpad within %s [ptr null]
  catchret from %c to label %handler
)ir";
    if (P != Path::Single)
      IR += R"ir(first:
  %a = catchswitch within none [label %filter] unwind to caller
filter:
  %b = catchpad within %a [ptr null]
  catchret from %b to label %handler
)ir";
    IR += "}\n";
    const auto C = printedFunction(IR.c_str(), Name);
    ASSERT_FALSE(C.empty());
    EXPECT_EQ(jumpIntoATry(C), "") << C;
    const auto Catch = C.rfind("} __except (");
    ASSERT_NE(Catch, std::string::npos) << C;
    EXPECT_EQ(countOf(C, "} __except ("), P == Path::Single ? 1u : 2u) << C;
    EXPECT_EQ(countOf(C, "work(1);"), 1u) << C;
    EXPECT_EQ(countOf(C, "work(2);"), 1u) << C;
    EXPECT_LT(C.find("work(1);"), Catch) << C;
    EXPECT_LT(Catch, C.find("work(2);")) << C;
    if (P == Path::Single) {
      EXPECT_EQ(countOf(C, "return "), 1u) << C;
      EXPECT_EQ(countOf(C, "goto "), 0u) << C;
      continue;
    }
    EXPECT_LT(C.find("work(0);"), C.find("goto L_handler;")) << C;
    EXPECT_LT(C.find("goto L_handler;"), C.find("work(5);")) << C;
    EXPECT_LT(C.find("work(5);"), C.find("work(1);")) << C;
    if (P == Path::Literal) {
      EXPECT_EQ(countOf(C, "goto "), 1u) << C;
      EXPECT_EQ(countOf(C, "return 3;"), 1u) << C;
      EXPECT_LT(Catch, C.find("L_handler:")) << C;
      EXPECT_LT(C.find("L_handler:"), C.find("work(2);")) << C;
      EXPECT_LT(C.find("work(1);"), C.find("return 3;")) << C;
      EXPECT_LT(C.find("return 3;"), Catch) << C;
      EXPECT_LT(C.find("work(2);"), C.rfind("return ")) << C;
    } else {
      EXPECT_EQ(countOf(C, "return "), 1u) << C;
      EXPECT_EQ(countOf(C, "goto L_done;"), 1u) << C;
      EXPECT_LT(C.find("work(2);"), C.find("L_done:")) << C;
    }
    EXPECT_EQ(countOf(C, "work(4);"), P == Path::Work ? 1u : 0u) << C;
  }
}

TEST(SEHSharedTryLayout, ASourceMarkerOnOneEdgeDoesNotRequireASecondTransfer) {
  const std::string Function = printedFunction(R"ir(
declare void @llvm.sideeffect()
declare void @llvm.donothing()
define i32 @split_reject(i1 %x,i1 %y) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %test unwind label %pad
test:
  br i1 %x, label %via, label %a
via:
  call void @llvm.sideeffect()
  br label %reject
a:
  invoke void @work(i32 1) to label %again unwind label %pad
again:
  br i1 %y, label %reject, label %b
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
reject:
  call void @llvm.donothing()
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
handler:
  br label %done
done:
  %value = phi i32 [ 0, %reject ], [ 1, %end ], [ 0, %handler ]
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "split_reject");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "goto "), 0u) << Function;
  EXPECT_EQ(countOf(Function, "L_via"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "L_reject"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "work("), 2u) << Function;
  const auto First = Function.find("work(1)");
  const auto Second = Function.find("work(2)");
  ASSERT_NE(Second, std::string::npos) << Function;
  EXPECT_LT(Function.find("return 0;"), First) << Function;
  EXPECT_LT(Function.find("return 0;", First), Second) << Function;
  EXPECT_LT(Second, Function.find("} __except (")) << Function;
}

TEST(SEHSharedTryLayout, ASplitEdgeWithWorkKeepsItsOwnCall) {
  const std::string Function = printedFunction(R"ir(
declare void @touch() nounwind
declare void @llvm.donothing()
define i32 @split_work(i1 %x,i1 %y) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %test unwind label %pad
test:
  br i1 %x, label %via, label %a
via:
  call void @touch()
  br label %reject
a:
  invoke void @work(i32 1) to label %again unwind label %pad
again:
  br i1 %y, label %reject, label %b
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
reject:
  call void @llvm.donothing()
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
handler:
  br label %done
done:
  %value = phi i32 [ 0, %reject ], [ 1, %end ], [ 0, %handler ]
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "split_work");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(countOf(Function, "touch();"), 1u) << Function;
  EXPECT_LT(Function.find("touch();"), Function.find("work(1);")) << Function;
  EXPECT_EQ(countOf(Function, "work(1);"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "work(2);"), 1u) << Function;
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
}

TEST(SEHSharedTryLayout, SharedEndsStayWithTheCallsThatCanReachThem) {
  const std::string Function = printedFunction(R"ir(
define i32 @shared_ends(i1 %x,i1 %y,i1 %z,i1 %w) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %x, label %one, label %b
b:
  br i1 %y, label %two, label %c
c:
  br i1 %z, label %one, label %d
d:
  br i1 %w, label %two, label %e
e:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
handler:
  br label %done
one:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
two:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  %value = phi i32 [ 6, %one ], [ 8, %end ], [ 9, %two ], [ 7, %handler ]
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "shared_ends");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "__leave;"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "L_handler"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "L_done"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "goto L_one;"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "goto L_two;"), 2u) << Function;
  EXPECT_LT(Function.find(" = 8;"), Function.find("__leave;")) << Function;
  EXPECT_LT(Function.find("__leave;"), Function.find("L_one:")) << Function;
  EXPECT_LT(Function.find("L_one:"), Function.find(" = 6;")) << Function;
  EXPECT_LT(Function.find(" = 6;"), Function.rfind("__leave;")) << Function;
  EXPECT_LT(Function.rfind("__leave;"), Function.find("L_two:")) << Function;
  EXPECT_LT(Function.find("L_two:"), Function.find(" = 9;")) << Function;
  EXPECT_LT(Function.find(" = 9;"), Function.find("} __except (")) << Function;
  EXPECT_EQ(countOf(Function, " = 7;"), 1u) << Function;
  EXPECT_LT(Function.find("} __except ("), Function.find(" = 7;")) << Function;
  EXPECT_LT(Function.find(" = 7;"), Function.find("return value")) << Function;
}

// The label after a choice need not be the whole of the arm. One
// edge carries its PHI copy; the other sets the same PHI after a call.
TEST(SEHSharedTryLayout, TheLastArmMayFallThroughAnExcept) {
  const std::string Function = printedFunction(R"ir(
define i32 @normal_arm(i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %a unwind label %pad
a:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %early, label %end, label %b
b:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  %value = phi i32 [ 6, %test ], [ 8, %b ]
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 %value
pad:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
  invoke void @llvm.seh.try.begin() to label %b unwind label %pad
}
)ir",
                                               "normal_arm");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "} __except ("), 2u) << Function;
  EXPECT_EQ(countOf(Function, "__leave;"), 0u) << Function;
  // The first try and its handler both continue at b. The second
  // handler still needs the label to retry the work there.
  EXPECT_EQ(countOf(Function, "goto L_b;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "goto L_done;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "} else {"), 0u) << Function;
  EXPECT_LT(Function.find(" = 6;"), Function.find("goto L_done;")) << Function;
  EXPECT_LT(Function.find("goto L_done;"), Function.find("} __except ("))
      << Function;
  EXPECT_LT(Function.find("} __except ("), Function.find("L_b:")) << Function;
  EXPECT_LT(Function.find("L_b:"), Function.find("work(2);")) << Function;
  EXPECT_LT(Function.find("work(2);"), Function.find(" = 8;")) << Function;
  EXPECT_LT(Function.find(" = 8;"), Function.find("goto L_b;")) << Function;
}

TEST(SEHSharedTryLayout, AdjacentCasesShareOneCopyAndBreak) {
  const std::string Function = printedFunction(R"ir(
define i32 @selected_case(i1 %upper, i1 %lower) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %head unwind label %pad
head:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  %hi = select i1 %upper, i32 2, i32 0
  %lo = zext i1 %lower to i32
  %key = or i32 %hi, %lo
  switch i32 %key, label %end [
    i32 0, label %join
    i32 2, label %join
    i32 1, label %other
  ]
join:
  %picked = phi i32 [ 5, %test ], [ 5, %test ], [ 7, %retry ]
  ret i32 %picked
other:
  invoke void @work(i32 2) to label %retry unwind label %pad
retry:
  br label %join
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 0
pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir",
                                               "selected_case");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "} __finally {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, " = 5;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, " = 7;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "break;"), 1u) << Function;
  EXPECT_LT(Function.find("case 0:"), Function.find("case 2:")) << Function;
  EXPECT_LT(Function.find("case 2:"), Function.find(" = 5;")) << Function;
  EXPECT_LT(Function.find(" = 5;"), Function.find("break;")) << Function;
  EXPECT_LT(Function.find("break;"), Function.find("case 1:")) << Function;
  EXPECT_LT(Function.find("case 1:"), Function.find("default:")) << Function;
  EXPECT_LT(Function.find("default:"), Function.find("L_join:")) << Function;
  EXPECT_EQ(countOf(Function, "goto L_join;"), 1u) << Function;
  EXPECT_LT(Function.find("work(2);"), Function.find(" = 7;")) << Function;
  EXPECT_LT(Function.find(" = 7;"), Function.find("goto L_join;")) << Function;
}

TEST(SEHSharedTryLayout, AFallthroughArmKeepsItsIncomingValue) {
  const std::string Function = printedFunction(R"ir(
define i32 @selected(i1 %direct, i1 %again) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %head unwind label %pad
head:
  invoke void @work(i32 1) to label %test unwind label %pad
test:
  br i1 %direct, label %join, label %other
join:
  %picked = phi i32 [ 5, %test ], [ 7, %retry ]
  ret i32 %picked
other:
  invoke void @work(i32 2) to label %retry unwind label %pad
retry:
  br i1 %again, label %join, label %end
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 0
pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir",
                                               "selected");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "} __finally {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "neverd_seh_normal = 0;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, " = 5;"), 1u) << Function;
  EXPECT_EQ(countOf(Function, " = 7;"), 1u) << Function;
  EXPECT_LT(Function.find("if (direct)"), Function.find(" = 5;")) << Function;
  EXPECT_LT(Function.find(" = 5;"), Function.find("L_join:")) << Function;
  EXPECT_EQ(countOf(Function, "goto L_join;"), 1u) << Function;
  EXPECT_LT(Function.find(" = 5;"), Function.find("} else {")) << Function;
  EXPECT_LT(Function.find("work(2);"), Function.find(" = 7;")) << Function;
  EXPECT_LT(Function.find(" = 7;"), Function.rfind("goto L_join;")) << Function;
  EXPECT_EQ(countOf(Function, "__leave;"), 0u) << Function;
  EXPECT_EQ(countOf(Function, "neverd_seh_normal = 1;"), 2u) << Function;
  EXPECT_LT(Function.find("goto L_join;"),
            Function.rfind("neverd_seh_normal = 1;"))
      << Function;
  EXPECT_EQ(Function.find("} else {", Function.find("work(2);")),
            std::string::npos)
      << Function;
}

TEST(SEHSharedTryLayout, AnInnerFinallyFallsThroughUnderTheOuterTry) {
  const std::string Function = printedFunction(R"ir(
declare void @inner_end(i8, ptr)
define i32 @inside_cleanup(i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %outer.a unwind label %outer.pad
outer.a:
  invoke void @work(i32 1) to label %inner.begin unwind label %outer.pad
inner.begin:
  invoke void @llvm.seh.try.begin() to label %inner.a unwind label %inner.pad
inner.a:
  invoke void @work(i32 2) to label %inner.end unwind label %inner.pad
inner.end:
  invoke void @llvm.seh.try.end() to label %outer.b unwind label %inner.pad
outer.b:
  invoke void @work(i32 3) to label %outer.next unwind label %outer.pad
outer.next:
  br i1 %early, label %leave, label %outer.end
leave:
  ret i32 1
outer.end:
  invoke void @llvm.seh.try.end() to label %done unwind label %outer.pad
done:
  ret i32 0
inner.pad:
  %child = cleanuppad within none []
  call void @inner_end(i8 1, ptr null) [ "funclet"(token %child) ]
  cleanupret from %child unwind label %outer.pad
outer.pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir",
                                               "inside_cleanup");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "} __finally {"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "L_outer_b"), 0u) << Function;
  const auto First = Function.find("work(2);");
  const auto Flag = Function.find("neverd_seh_normal = 1;", First);
  const auto Inner = Function.find("} __finally {");
  const auto Clear = Function.find("neverd_seh_normal = 0;", Inner);
  const auto Next = Function.find("work(3);");
  EXPECT_LT(First, Flag) << Function;
  EXPECT_LT(Flag, Inner) << Function;
  EXPECT_LT(Inner, Clear) << Function;
  EXPECT_LT(Clear, Next) << Function;
  EXPECT_LT(Next, Function.rfind("} __finally {")) << Function;
  EXPECT_EQ(countOf(Function, "neverd_seh_normal = 1;"), 3u) << Function;
}

// An `__except` inside a `__finally` whose handler goes on under the
// `__finally`: the clause's jump stays inside the outer try, so it sets no
// flag, and the handler's block, reached with the flag clear, clears nothing.
// A block reached from outside the `__finally` does clear it.
TEST(SEHSharedTryLayout, AHandlerUnderTheScopeAroundItsClauseStaysInThatTry) {
  const std::string Function = printedFunction(R"ir(
define i32 @handled_inside(i1 %early) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %outer.a unwind label %outer.pad
outer.a:
  invoke void @work(i32 1) to label %inner.begin unwind label %outer.pad
inner.begin:
  invoke void @llvm.seh.try.begin() to label %inner.a unwind label %inner.pad
inner.a:
  invoke void @work(i32 2) to label %inner.end unwind label %inner.pad
inner.end:
  invoke void @llvm.seh.try.end() to label %outer.b unwind label %inner.pad
handler:
  invoke void @llvm.seh.try.begin() to label %outer.b unwind label %outer.pad
outer.b:
  invoke void @work(i32 3) to label %outer.next unwind label %outer.pad
outer.next:
  br i1 %early, label %leave, label %outer.end
leave:
  ret i32 1
outer.end:
  invoke void @llvm.seh.try.end() to label %done unwind label %outer.pad
done:
  ret i32 0
inner.pad:
  %inner.switch = catchswitch within none [label %inner.catch] unwind label %outer.pad
inner.catch:
  %inner.caught = catchpad within %inner.switch [ptr null]
  catchret from %inner.caught to label %handler
outer.pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir",
                                               "handled_inside");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(countOf(Function, "__try {"), 2u) << Function;
  EXPECT_EQ(countOf(Function, "} __finally {"), 1u) << Function;
  EXPECT_EQ(countOf(Function, "} __except ("), 1u) << Function;
  // Both paths continue under the outer try. There is no flag
  // assignment or transfer between the inner clause and the call.
  EXPECT_NE(Function.find(") {\n        }\n        work(3);"),
            std::string::npos)
      << Function;
  EXPECT_EQ(Function.find("L_outer_b"), std::string::npos) << Function;
  EXPECT_EQ(countOf(Function, "neverd_seh_normal = 0;"), 1u) << Function;
  EXPECT_NE(Function.find(
                "    neverd_seh_normal = 0;\n    __try {\n        work(1);"),
            std::string::npos)
      << Function;
  // The return inside the scope and the jump out of it at its end set it.
  EXPECT_EQ(countOf(Function, "neverd_seh_normal = 1;"), 2u) << Function;
}

} // namespace
