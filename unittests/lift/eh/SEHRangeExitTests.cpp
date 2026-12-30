//===- SEHRangeExitTests.cpp - Ways out of one closed SEH range ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// LLVM C prints one closed `llvm.seh.try.begin`/`llvm.seh.try.end` range as
/// a `__try` statement in block order. Control leaves that statement for the
/// block printed after it, both from the try's end and from its clause, but
/// either may go on at another block. The try's end then jumps where its
/// marker's normal edge goes: from inside an `__except` try, and after a
/// `__finally` statement, which only its end reaches, since a jump out of
/// that try runs the termination code. A clause's first block that only
/// jumps prints nothing of its own, so the clause prints its jump: the
/// edge's copies, and a goto unless it goes on at the block printed next.
///
/// A `__finally`'s funclet may also jump out to the function's own code, as
/// a `goto` or a `return` in it compiles to. That code goes on under the
/// scopes around the `__finally`, so the clause prints a goto to it, and
/// sets the normal-exit flag first where the goto leaves the try of another
/// `__finally`.  A goto into a `__try` has no C form.
///
//===----------------------------------------------------------------------===//

#include "PrintedTries.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <string>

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

/// The definition of \p Name in the LLVM C of \p Body.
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
  const size_t Start = Source.find((Name + "(").str());
  if (Start == std::string::npos) {
    ADD_FAILURE() << Source;
    return {};
  }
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

// The handler goes on at the block printed after the statement, the try's
// end at another one. Before, the try's end ran into the handler's block,
// and the clause printed nothing, losing the handler's copy.
TEST(SEHRangeExit, EachWayOutKeepsItsCopiesAndItsJump) {
  const std::string Function = printedFunction(R"ir(
define i32 @split(i32 %a) personality ptr @__C_specific_handler {
entry:
  %raise = icmp eq i32 %a, 7
  br i1 %raise, label %begin, label %other
begin:
  invoke void @llvm.seh.try.begin() to label %body unwind label %dispatch
body:
  invoke void @work(i32 1) to label %end unwind label %dispatch
end:
  invoke void @llvm.seh.try.end() to label %out unwind label %dispatch
other:
  br label %join
join:
  %value = phi i32 [ 37, %other ], [ 41, %handler ]
  call void @work(i32 %value)
  %next = add i32 %value, 1
  br label %out
out:
  %result = phi i32 [ %next, %join ], [ 99, %end ]
  ret i32 %result
handler:
  br label %join
dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "split");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Try = braced(Function, "__try {");
  ASSERT_FALSE(Try.empty()) << Function;
  // The try's end stores its own value, 99, and jumps to the return.
  EXPECT_TRUE(Try.contains(" = 99;") || Try.contains(" = 0x63;")) << Function;
  EXPECT_NE(Try.find("goto L_out;"), llvm::StringRef::npos) << Function;
  // The clause sets the handler's value and falls into its block.
  const llvm::StringRef Clause = braced(Function, "__except (");
  ASSERT_FALSE(Clause.empty()) << Function;
  EXPECT_NE(Clause.find(" = 0x29;"), llvm::StringRef::npos) << Function;
  EXPECT_EQ(Clause.find("goto"), llvm::StringRef::npos) << Function;
}

// A handler that only calls, laid out right before the block it goes on at.
// A block of one call that only a jump from later text reaches prints with that
// jump. The pad's return, which lies at the end of the function, is no jump of
// the text. Before, the call printed nowhere.
TEST(SEHRangeExit, AHandlersOnlyCallPrints) {
  const std::string Function = printedFunction(R"ir(
define void @once(i32 %a) personality ptr @__C_specific_handler {
entry:
  br label %begin
begin:
  invoke void @llvm.seh.try.begin() to label %body unwind label %dispatch
body:
  invoke void @work(i32 %a) to label %end unwind label %dispatch
end:
  invoke void @llvm.seh.try.end() to label %out unwind label %dispatch
handler:
  call void @work(i32 41)
  br label %out
out:
  call void @work(i32 99)
  ret void
dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "once");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Text(Function);
  EXPECT_EQ(Text.count("work(41)") + Text.count("work(0x29)"), 1u) << Function;
  EXPECT_EQ(Text.count("work(99)") + Text.count("work(0x63)"), 1u) << Function;
  const llvm::StringRef Clause = braced(Function, "__except (");
  EXPECT_TRUE(Clause.contains("work(41)") || Clause.contains("work(0x29)"))
      << Function;
}

// The handler goes on at a block printed later than the one after the
// statement, which the try's end goes on at. Before, the clause printed
// nothing and the handler returned the try's value.
TEST(SEHRangeExit, AHandlerJumpsToALaterBlock) {
  const std::string Function = printedFunction(R"ir(
define i32 @later(i32 %a) personality ptr @__C_specific_handler {
entry:
  %raise = icmp eq i32 %a, 7
  br i1 %raise, label %begin, label %other
begin:
  invoke void @llvm.seh.try.begin() to label %body unwind label %dispatch
body:
  invoke void @work(i32 1) to label %end unwind label %dispatch
end:
  invoke void @llvm.seh.try.end() to label %out unwind label %dispatch
out:
  call void @work(i32 99)
  ret i32 99
other:
  br label %join
join:
  %value = phi i32 [ 37, %other ], [ 41, %handler ]
  call void @work(i32 %value)
  ret i32 %value
handler:
  br label %join
dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "later");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Try = braced(Function, "__try {");
  ASSERT_FALSE(Try.empty()) << Function;
  EXPECT_EQ(Try.find("goto"), llvm::StringRef::npos) << Function;
  const llvm::StringRef Clause = braced(Function, "__except (");
  ASSERT_FALSE(Clause.empty()) << Function;
  EXPECT_NE(Clause.find(" = 0x29;"), llvm::StringRef::npos) << Function;
  EXPECT_NE(Clause.find("goto L_join;"), llvm::StringRef::npos) << Function;
}

// In IR the handler immediately precedes the join. In C its catch body
// precedes the normal path's writes, including the other PHI input.
TEST(SEHRangeExit, AHandlerSkipsTheNormalPathsCopies) {
  const std::string Function = printedFunction(R"ir(
define i32 @handler_join() personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %dispatch
body:
  invoke void @work(i32 1) to label %end unwind label %dispatch
end:
  invoke void @llvm.seh.try.end() to label %normal unwind label %dispatch
normal:
  call void @work(i32 99)
  br label %join
handler:
  call void @work(i32 31)
  br label %join
join:
  %out = phi i32 [ 101, %normal ], [ 31, %handler ]
  call void @work(i32 %out)
  ret i32 %out
dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "handler_join");
  ASSERT_FALSE(Function.empty());
  const llvm::StringRef Clause = braced(Function, "__except (");
  ASSERT_FALSE(Clause.empty()) << Function;
  EXPECT_TRUE(Clause.contains("goto L_join;")) << Function;
  EXPECT_LT(Function.find("work(99)"), Function.find("L_join:")) << Function;
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
}

// Each way out of the handler's loop has a block of its own that only jumps.
// The branch prints its copies and its goto; at the place of the block nothing
// prints, where the loop goes on.
TEST(SEHRangeExit, AWayOutOfAHandlersLoopPrintsOnce) {
  const std::string Function = printedFunction(R"ir(
declare i32 @next(i32)
define i32 @loops(i32 %a) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %dispatch
body:
  %got = invoke i32 @next(i32 %a) to label %end unwind label %dispatch
handler:
  br label %loop
loop:
  %at = phi i32 [ 0, %handler ], [ %more, %again ]
  %sum = phi i32 [ 0, %handler ], [ %total, %again ]
  %part = call i32 @next(i32 %at)
  %total = add i32 %sum, %part
  %enough = icmp sgt i32 %total, 7
  br i1 %enough, label %leave, label %again
leave:
  br label %out
again:
  call void @work(i32 %at)
  %more = add i32 %at, 1
  %done = icmp eq i32 %more, %a
  br i1 %done, label %last, label %loop
last:
  br label %out
end:
  invoke void @llvm.seh.try.end() to label %out unwind label %dispatch
out:
  %result = phi i32 [ %got, %end ], [ %total, %leave ], [ %total, %last ]
  ret i32 %result
dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "loops");
  const llvm::StringRef Clause = braced(Function, "__except");
  const llvm::StringRef Enough = braced(Clause, "if (");
  ASSERT_TRUE(Enough.contains("goto ")) << Function;
  const llvm::StringRef Behind =
      Clause.drop_front(Enough.end() - Clause.begin()).ltrim();
  EXPECT_TRUE(Behind.starts_with("work(")) << Function;
}

// A __finally range whose end goes on at a block printed later. A goto out
// of the try would run the termination code, so the jump follows the
// statement, which only the try's end reaches. Before, the try's end ran
// into the next block.
TEST(SEHRangeExit, AFinallyRangeJumpsAfterItsStatement) {
  const std::string Function = printedFunction(R"ir(
define i32 @finally_jump(i1 %c) personality ptr @__C_specific_handler {
entry:
  br i1 %c, label %begin, label %other
begin:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %out unwind label %pad
other:
  call void @work(i32 5)
  br label %out
out:
  %r = phi i32 [ 7, %end ], [ 8, %other ]
  ret i32 %r
pad:
  %cleanup = cleanuppad within none []
  call void @ended(i8 1, ptr null) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir",
                                               "finally_jump");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Try = braced(Function, "__try {");
  ASSERT_FALSE(Try.empty()) << Function;
  EXPECT_EQ(Try.find("goto"), llvm::StringRef::npos) << Function;
  const llvm::StringRef Clause = braced(Function, "__finally {");
  ASSERT_FALSE(Clause.empty()) << Function;
  const size_t After = Clause.end() - Function.data();
  const size_t Jump = Function.find("goto L_out;", After);
  ASSERT_NE(Jump, std::string::npos) << Function;
  EXPECT_LT(Jump, Function.find("work(5)", After)) << Function;
}

/// Nested `__finally` ranges whose inner funclet jumps out to \p Exit, a block
/// of the outer range, when %a is 3.  \p Leave is the outer range's code
/// from that block on.
std::string jumpOutOf(const char *Exit, const char *Leave) {
  return std::string(R"ir(
define void @jump_out(i32 %a, ptr %p) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %outer unwind label %opad
outer:
  invoke void @llvm.seh.try.begin() to label %inner unwind label %ipad
inner:
  invoke void @work(i32 1) to label %inner.end unwind label %ipad
inner.end:
  invoke void @llvm.seh.try.end() to label %inner.normal unwind label %ipad
inner.normal:
  invoke void @work(i32 2) to label %leave unwind label %opad
)ir") + Leave +
         R"ir(
done:
  call void @work(i32 5)
  ret void
ipad:
  %ip = cleanuppad within none []
  %jump = icmp eq i32 %a, 3
  br i1 %jump, label %ijump, label %idone
ijump:
  store i32 6, ptr %p, align 4
  br label %)ir" +
         Exit + R"ir(
idone:
  cleanupret from %ip unwind label %opad
opad:
  %op = cleanuppad within none []
  store i32 7, ptr %p, align 4
  cleanupret from %op unwind to caller
}
)ir";
}

// The inner `__finally` jumps out to code of the outer try. The goto stays
// inside that try, so the outer `__finally` does not run for it. Before,
// the plan walked the jump into the function's code and printed no try.
TEST(SEHRangeExit, AFinallyJumpsOutUnderTheTryAroundIt) {
  const std::string Text = jumpOutOf("leave", R"ir(
leave:
  invoke void @work(i32 4) to label %outer.end unwind label %opad
outer.end:
  invoke void @llvm.seh.try.end() to label %done unwind label %opad
)ir");
  const std::string Function = printedFunction(Text.c_str(), "jump_out");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(Function.find("not lowered"), std::string::npos) << Function;
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Inner = braced(Function, "__finally {");
  ASSERT_FALSE(Inner.empty()) << Function;
  EXPECT_NE(Inner.find("goto L_leave;"), llvm::StringRef::npos) << Function;
  const size_t Capture =
      Function.find("__neverd_seh_save(__neverd_seh_state);");
  ASSERT_NE(Capture, std::string::npos) << Function;
  EXPECT_LT(Function.find("__try {"), Capture) << Function;
  EXPECT_LT(Capture, Function.find("__try {", Function.find("__try {") + 1))
      << Function;
  EXPECT_NE(Function.find("if (__neverd_seh_resume) goto L_leave;", Capture),
            std::string::npos)
      << Function;
  EXPECT_TRUE(Inner.contains("__neverd_seh_restore(")) << Function;
  EXPECT_EQ(Function.find("noreturn"), std::string::npos) << Function;
  EXPECT_EQ(Inner.find("neverd_seh_normal = 1;"), llvm::StringRef::npos)
      << Function;
  EXPECT_NE(Function.find("L_leave:"), std::string::npos) << Function;
}

// The block the inner `__finally` jumps out to only ends the outer try, so
// the goto lands past that try's end: it leaves the try of a `__finally`,
// whose termination code must not run, and sets the normal-exit flag first.
TEST(SEHRangeExit, AFinallyJumpsOutPastTheEndOfTheTryAroundIt) {
  const std::string Text = jumpOutOf("leave", R"ir(
leave:
  invoke void @llvm.seh.try.end() to label %done unwind label %opad
)ir");
  const std::string Function = printedFunction(Text.c_str(), "jump_out");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(Function.find("not lowered"), std::string::npos) << Function;
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Inner = braced(Function, "__finally {");
  ASSERT_FALSE(Inner.empty()) << Function;
  const size_t Jump = Inner.find("goto L_done;");
  ASSERT_NE(Jump, llvm::StringRef::npos) << Function;
  const size_t Flag = Inner.take_front(Jump).rfind("neverd_seh_normal = 1;");
  ASSERT_NE(Flag, llvm::StringRef::npos) << Function;
  // Both forms leave the outer try. Its normal flag must already be set
  // when the outlined cleanup restores the parent.
  const auto Exit = Inner.slice(Flag, Jump);
  EXPECT_TRUE(Exit.contains("__neverd_seh_resume = 1;")) << Function;
  EXPECT_TRUE(
      Exit.contains("__neverd_seh_restore(__neverd_seh_state, (void *)0);"))
      << Function;
  EXPECT_TRUE(Exit.rtrim().ends_with("#else")) << Function;
  EXPECT_NE(Function.find("if (__neverd_seh_resume) goto L_done;"),
            std::string::npos)
      << Function;
}

// A funclet that only jumps out names no scope it unwinds to: its range
// begins in the outer try, which holds it. Before, the plan put it outside
// every try and printed none.
TEST(SEHRangeExit, AFinallyThatOnlyJumpsOutIsPlacedByItsRange) {
  const std::string Function = printedFunction(R"ir(
define void @only_jumps(ptr %p) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %outer unwind label %opad
outer:
  invoke void @llvm.seh.try.begin() to label %inner unwind label %ipad
inner:
  invoke void @work(i32 1) to label %inner.end unwind label %ipad
inner.end:
  invoke void @llvm.seh.try.end() to label %inner.normal unwind label %ipad
inner.normal:
  invoke void @work(i32 2) to label %leave unwind label %opad
leave:
  invoke void @llvm.seh.try.end() to label %done unwind label %opad
done:
  call void @work(i32 5)
  ret void
ipad:
  %ip = cleanuppad within none []
  store i32 6, ptr %p, align 4
  br label %leave
opad:
  %op = cleanuppad within none []
  store i32 7, ptr %p, align 4
  cleanupret from %op unwind to caller
}
)ir",
                                               "only_jumps");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(Function.find("not lowered"), std::string::npos) << Function;
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Outer = braced(Function, "__try {");
  ASSERT_FALSE(Outer.empty()) << Function;
  const llvm::StringRef Inner = braced(Outer.drop_front(1), "__finally {");
  ASSERT_FALSE(Inner.empty()) << Function;
  EXPECT_NE(Inner.find("goto L_done;"), llvm::StringRef::npos) << Function;
  EXPECT_EQ(Function.find("seh_cleanup_done"), std::string::npos) << Function;
}

// A jump out of a `__finally` back into its own try has no C form: the
// function prints no goto into a try.
TEST(SEHRangeExit, AFinallyThatJumpsIntoATryPrintsNoGotoIntoIt) {
  const std::string Text = jumpOutOf("inner", R"ir(
leave:
  invoke void @work(i32 4) to label %outer.end unwind label %opad
outer.end:
  invoke void @llvm.seh.try.end() to label %done unwind label %opad
)ir");
  const std::string Function = printedFunction(Text.c_str(), "jump_out");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  EXPECT_EQ(Function.find("__try {"), std::string::npos) << Function;
  EXPECT_NE(Function.find("not lowered"), std::string::npos) << Function;
}

// A closed __finally inside a closed __except prints in the lexical form,
// whose __finally goes on unwinding where its last block ends. A cleanup
// that branches ends the clause in two blocks: the one printed first jumps
// to the clause's end. Before, it ran on into the next block, here the
// store of 7.
TEST(SEHRangeExit, ALexicalFinallyThatBranchesEndsOnceForEachWayOut) {
  const std::string Function = printedFunction(R"ir(
define void @branchy(i32 %a, ptr %p) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %outer unwind label %dispatch
outer:
  invoke void @llvm.seh.try.begin() to label %inner unwind label %pad
inner:
  invoke void @work(i32 1) to label %inner.end unwind label %pad
inner.end:
  invoke void @llvm.seh.try.end() to label %outer.end unwind label %pad
outer.end:
  invoke void @llvm.seh.try.end() to label %done unwind label %dispatch
done:
  ret void
handler:
  call void @work(i32 9)
  br label %done
pad:
  %cleanup = cleanuppad within none []
  %skip = icmp eq i32 %a, 0
  br i1 %skip, label %quit, label %store
quit:
  cleanupret from %cleanup unwind label %dispatch
store:
  store i32 7, ptr %p, align 4
  cleanupret from %cleanup unwind label %dispatch
dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
}
)ir",
                                               "branchy");
  ASSERT_FALSE(Function.empty());
  EXPECT_EQ(jumpIntoATry(Function), "") << Function;
  const llvm::StringRef Clause = braced(Function, "__finally {");
  ASSERT_FALSE(Clause.empty()) << Function;
  EXPECT_NE(Clause.find("= 7;"), llvm::StringRef::npos) << Function;
  // A way out that does not jump is the clause's last statement: only a
  // closing brace or the clause's end label follows it.
  llvm::SmallVector<llvm::StringRef, 32> Lines;
  Clause.split(Lines, '\n');
  for (size_t I = 0; I + 1 < Lines.size(); ++I) {
    if (!Lines[I].contains("/* __finally */") || Lines[I].contains("goto"))
      continue;
    const llvm::StringRef Next = Lines[I + 1].trim();
    EXPECT_TRUE(Next.starts_with("}") ||
                (Next.starts_with("seh_finally_end") && Next.ends_with(":;")))
        << Function;
  }
}

} // namespace
