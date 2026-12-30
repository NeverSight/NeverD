//===- SEHFaultCareTests.cpp - What a fault in guarded code can show ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A handler that a memory access or a division enters, and no call, sees the
/// function as the access left it. Lifted IR keeps the accesses of guarded
/// code volatile for that. Printed C is compiled again, and Clang can lose
/// two things over such a fault: a value it keeps in a register that the
/// exception dispatch overwrites, and the `__try` a block is in behind a jump
/// out of one. These are the plans that find such code, over small graphs,
/// and what the two C views print for them.
///
//===----------------------------------------------------------------------===//

#include "COFFSEHFaults.h"
#include "COFFSEHHolds.h"
#include "COFFSEHStates.h"
#include "MedLLVMEHHelpers.h"
#include "MedLLVMGuardedAccesses.h"
#include "core/HighBodyBuilder.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/ir/SourceCallTypeHint.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <functional>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace neverd;
using c_stub::ConstantComputations;
using c_stub::SEHStateFlow;
using Kind = ConstantComputations::Kind;
using med_llvm_eh::FrameReaders;

// --- The `__try` a jump out of one leaves its target in ---

TEST(SEHStateFlow, AJumpOutOfATryNeedsTheStateBack) {
  SEHStateFlow Flow;
  const unsigned Try = Flow.add(true), Landing = Flow.add(),
                 Behind = Flow.add(true);
  Flow.enter(Try);
  Flow.go(Try, Landing, true);
  Flow.go(Landing, Behind);
  EXPECT_EQ(Flow.landings(), std::vector<unsigned>{Landing});
}

TEST(SEHStateFlow, AnotherWayBringsTheRightState) {
  SEHStateFlow Flow;
  const unsigned Try = Flow.add(true), Landing = Flow.add(true),
                 Handler = Flow.add();
  Flow.enter(Try);
  Flow.enter(Handler);
  Flow.go(Try, Landing, true);
  Flow.go(Handler, Landing);
  EXPECT_TRUE(Flow.landings().empty());
}

TEST(SEHStateFlow, CodeThatCannotRaiseMayStayInTheTry) {
  SEHStateFlow Flow;
  const unsigned Try = Flow.add(true), Landing = Flow.add(),
                 Inner = Flow.add(true);
  Flow.enter(Try);
  Flow.go(Try, Landing, true);
  // What may raise behind the landing begins with a `__try` of its own.
  Flow.enter(Inner);
  Flow.go(Landing, Inner);
  EXPECT_TRUE(Flow.landings().empty());
}

TEST(SEHStateFlow, OneLandingSettlesWhatItLeadsTo) {
  SEHStateFlow Flow;
  const unsigned Try = Flow.add(true), First = Flow.add(true),
                 Second = Flow.add(true), Apart = Flow.add(true);
  Flow.enter(Try);
  Flow.go(Try, First, true);
  Flow.go(Try, Second, true);
  Flow.go(Try, Apart, true);
  Flow.go(First, Second);
  EXPECT_EQ(Flow.landings(), (std::vector<unsigned>{First, Apart}));
}

// --- The constants a compiler computes once for code before and behind ---

/// Points of a function with one `__try`: the entry, the guarded code, the
/// handler, and what follows both.
struct OneTry {
  enum : size_t { Entry, Guarded, Handler, After, Points };
  ConstantComputations Constants{Points};

  OneTry() {
    Constants.go(Entry, Guarded);
    Constants.go(Guarded, Handler);
    Constants.go(Guarded, After);
    Constants.go(Handler, After);
  }
  bool spanFault() const { return Constants.spanFault(Handler); }
};

TEST(SEHFaultConstants, OneComputationServesBothSidesOfTheFault) {
  OneTry F;
  F.Constants.need(OneTry::Entry, Kind::Address, 1);
  EXPECT_FALSE(F.spanFault());
  F.Constants.need(OneTry::After, Kind::Address, 2);
  EXPECT_FALSE(F.spanFault());
  F.Constants.need(OneTry::After, Kind::Address, 1);
  EXPECT_TRUE(F.spanFault());
}

TEST(SEHFaultConstants, EachKindIsItsOwn) {
  OneTry F;
  F.Constants.need(OneTry::Entry, Kind::Address, 1);
  F.Constants.need(OneTry::After, Kind::Number, 1);
  F.Constants.need(OneTry::Handler, Kind::FrameAddress, 1);
  EXPECT_FALSE(F.spanFault());
}

TEST(SEHFaultConstants, AnExpandedCalleeMayNeedAnyAddress) {
  OneTry Before;
  Before.Constants.expand(OneTry::Entry);
  EXPECT_FALSE(Before.spanFault());
  Before.Constants.need(OneTry::After, Kind::Address, 1);
  EXPECT_TRUE(Before.spanFault());

  OneTry Number;
  Number.Constants.expand(OneTry::Entry);
  Number.Constants.need(OneTry::After, Kind::Number, 1);
  EXPECT_FALSE(Number.spanFault());

  OneTry Both;
  Both.Constants.expand(OneTry::Entry);
  Both.Constants.expand(OneTry::After);
  EXPECT_TRUE(Both.spanFault());
}

TEST(SEHFaultConstants, ALoopAroundTheTryComputesBeforeIt) {
  OneTry F;
  F.Constants.go(OneTry::After, OneTry::Guarded);
  EXPECT_TRUE(F.spanFault());
}

TEST(SEHFaultConstants, ANumberNoInstructionHoldsIsWide) {
  EXPECT_FALSE(c_stub::isWideNumber(0x7FFFFFFF, 8, Arch::X64));
  EXPECT_FALSE(c_stub::isWideNumber(0xFFFFFFFF, 8, Arch::X64));
  EXPECT_FALSE(c_stub::isWideNumber(~uint64_t(0), 8, Arch::X64));
  EXPECT_TRUE(c_stub::isWideNumber(0x100000000, 8, Arch::X64));
  EXPECT_FALSE(c_stub::isWideNumber(0x12345678, 4, Arch::X64));
  EXPECT_FALSE(c_stub::isWideNumber(0x12345678, 4, Arch::X86));
  EXPECT_FALSE(c_stub::isWideNumber(0xFFFF, 4, Arch::AArch64));
  EXPECT_FALSE(c_stub::isWideNumber(0xFFFF0000, 4, Arch::AArch64));
  EXPECT_TRUE(c_stub::isWideNumber(0x12345678, 4, Arch::AArch64));
}

// --- What LLVM C prints before such a definition ---

constexpr const char *X64Target = R"ir(
target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"
declare i32 @__C_specific_handler(...)
)ir";
constexpr const char *X86Target = R"ir(
target datalayout = "e-m:x-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:32-n8:16:32-a:0:32-S32"
target triple = "i686-pc-windows-msvc"
declare i32 @_except_handler3(...)
)ir";
constexpr const char *Prelude = R"ir(
@table = external global [4 x i32]
@__imp_memcpy = external global ptr
declare i32 @work(i32)
declare ptr @memcpy(ptr, ptr, i64)
declare i32 @llvm.smax.i32(i32, i32)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare i128 @__neverd_source_unknown_i128() "neverd.source.unknown-value"
)ir";

/// \p Body names the runtime handler of 64-bit code.
std::unique_ptr<llvm::Module> parsed(llvm::LLVMContext &Context,
                                     llvm::StringRef Body,
                                     Arch TheArch = Arch::X64) {
  std::string Text = ((TheArch == Arch::X64 ? X64Target : X86Target) +
                      llvm::Twine(Prelude) + Body)
                         .str();
  constexpr llvm::StringLiteral Handler = "ptr @__C_specific_handler";
  for (size_t At = 0; TheArch != Arch::X64 &&
                      (At = Text.find(Handler, At)) != std::string::npos;)
    Text.replace(At, Handler.size(), "ptr @_except_handler3");
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(Text, Diagnostic, Context);
  if (!Module) {
    ADD_FAILURE() << Diagnostic.getMessage().str() << " at line "
                  << Diagnostic.getLineNo();
    return nullptr;
  }
  EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  return Module;
}

/// The LLVM C of the definition `f` in \p Body, with the lines before it.
/// With \p Exact a call through an import's slot prints the pointer, else the
/// import's name.
std::string printed(llvm::StringRef Body, Arch TheArch = Arch::X64,
                    bool Exact = true) {
  llvm::LLVMContext Context;
  auto Module = parsed(Context, Body, TheArch);
  if (!Module)
    return {};
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.TheArch = TheArch;
  Options.Format = BinaryFormat::COFF;
  Options.PreserveLLVMFunctionTypes = Exact;
  EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  // The definition follows the last blank line before its opening brace.
  const size_t Opening = Source.find("f(uint32_t a) {");
  if (Opening == std::string::npos) {
    ADD_FAILURE() << Source;
    return {};
  }
  const size_t Before = Source.rfind("\n\n", Opening);
  const size_t End = Source.find("\n}\n", Opening);
  const size_t Start = Before == std::string::npos ? 0 : Before;
  return Source.substr(Start, End - Start);
}

/// `f` with one `__try` whose guarded code is \p Guarded, ended by a jump or
/// an invoke to `%end`. Its `__except` and its end go on at `%after`, which is
/// \p After.
std::string oneTry(llvm::StringRef Entry, llvm::StringRef Guarded,
                   llvm::StringRef After) {
  return (R"ir(
define i32 @f(i32 %a) personality ptr @__C_specific_handler {
entry:
)ir" + Entry +
          R"ir(
  invoke void @llvm.seh.try.begin() to label %body unwind label %dispatch
body:
)ir" + Guarded +
          R"ir(
end:
  invoke void @llvm.seh.try.end() to label %after unwind label %dispatch
dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
  store volatile i32 9, ptr @table, align 4
  br label %after
after:
)ir" + After +
          R"ir(
}
)ir")
      .str();
}

constexpr const char *Faults = R"ir(
  %read = load volatile i32, ptr inttoptr (i64 16 to ptr), align 4
  br label %end
)ir";

/// What a definition asks of its compiler over a fault.
enum class Care { None, NotExpanded, Held };

/// Check that \p C, one definition, asks for \p Expected and that \p Holds
/// of its `__try`s begin with a hold.
void expectCare(llvm::StringRef C, Care Expected, unsigned Holds) {
  EXPECT_EQ(C.count("__neverd_seh_hold();"), Holds) << C.str();
  // Each is the first statement of its `__try`.
  for (llvm::StringRef Rest = C; Rest.contains("__neverd_seh_hold();");
       Rest = Rest.split("__neverd_seh_hold();").second)
    EXPECT_TRUE(
        Rest.split("__neverd_seh_hold();").first.rtrim().ends_with("__try {"))
        << C.str();
  EXPECT_EQ(C.contains("__neverd_seh_held"), Expected == Care::Held) << C.str();
  EXPECT_EQ(C.contains("__declspec(noinline)"), Expected == Care::NotExpanded)
      << C.str();
  EXPECT_FALSE(C.contains("optnone")) << C.str();
}

TEST(SEHFaultCare, AValueReadBehindAFaultIsHeld) {
  const std::string C = printed(oneTry("", Faults, "  ret i32 %a"));
  expectCare(C, Care::Held, 1);
  // Nothing here needs a vector register.
  EXPECT_TRUE(
      llvm::StringRef(C).contains("__neverd_seh_held __neverd_seh_general\n"))
      << C;
}

TEST(SEHFaultCare, AnUnknownWideNumberPrintsAsNoCall) {
  // Only a call would bring the number in a vector register.
  const std::string C =
      printed(oneTry("  %unknown = call i128 @__neverd_source_unknown_i128()\n"
                     "  %low = trunc i128 %unknown to i32\n"
                     "  %sum = add i32 %low, %a\n",
                     Faults, "  ret i32 %sum"));
  EXPECT_TRUE(
      llvm::StringRef(C).contains("__neverd_seh_held __neverd_seh_general\n"))
      << C;
}

TEST(SEHFaultCare, WhatNeedsAVectorRegisterPrintsWithout) {
  const auto General = [](const std::string &C) {
    EXPECT_TRUE(llvm::StringRef(C).contains("__neverd_seh_held")) << C;
    return llvm::StringRef(C).contains(
        "__neverd_seh_held __neverd_seh_general\n");
  };
  constexpr const char *Declared = R"ir(
@rate = external global double
@former = external global double
@__imp__other = external global ptr
declare i128 @wide(i32)
declare i32 @_work(i32)
)ir";
  const auto Behind = [&](const char *First, bool Exact = true) {
    return General(printed(Declared + oneTry(First, Faults, "  ret i32 %a"),
                           Arch::X64, Exact));
  };
  // `_work` might be a name of the compiler's own, but this one is called.
  EXPECT_TRUE(Behind("  %got = call i32 @_work(i32 1)"));
  constexpr const char *ThroughSlot =
      "  %routine = load ptr, ptr @__imp__other, align 8\n"
      "  %got = call i32 %routine(i32 1)";
  EXPECT_TRUE(Behind(ThroughSlot));
  EXPECT_TRUE(Behind(ThroughSlot, /*Exact=*/false));
  // A result wider than a register comes in one, as a number does.
  EXPECT_FALSE(Behind("  %got = call i128 @wide(i32 1)"));
  EXPECT_FALSE(Behind("  store double 0.0, ptr @former, align 8"));
  EXPECT_FALSE(Behind("  %rate = load double, ptr @rate, align 8\n"
                      "  store double %rate, ptr @former, align 8"));
  std::string Returns = oneTry("", Faults,
                               "  %wide = zext i32 %a to i128\n"
                               "  ret i128 %wide");
  Returns.replace(Returns.find("i32 @f"), 3, "i128");
  EXPECT_FALSE(General(printed(Returns)));
  // Only on x64 does the compiler save the vector registers for a hold.
  EXPECT_FALSE(General(printed(oneTry("", Faults, "  ret i32 %a"), Arch::X86)));
}

TEST(SEHFaultCare, WhatNoMarkerTellsMayFault) {
  // The scope tables of lifted code are where the markers come from.
  std::string Unmarked = oneTry("",
                                "  %got = invoke i32 @work(i32 1) "
                                "to label %after unwind label %dispatch",
                                "  ret i32 4");
  const llvm::StringRef Begin =
      "invoke void @llvm.seh.try.begin() to label %body unwind label %dispatch";
  Unmarked.replace(Unmarked.find(Begin.str()), Begin.size(), "br label %body");
  const llvm::StringRef End =
      "end:\n  invoke void @llvm.seh.try.end() to label "
      "%after unwind label %dispatch\n";
  Unmarked.erase(Unmarked.find(End.str()), End.size());
  expectCare(printed(Unmarked), Care::NotExpanded, 0);
}

TEST(SEHFaultCare, AFaultThatKeepsNothingIsNotExpandedInACaller) {
  expectCare(printed(oneTry("", Faults, "  ret i32 4")), Care::NotExpanded, 0);
}

TEST(SEHFaultCare, OnlyWhatFaultsByItselfNeedsCare) {
  // A call is a way to the handler that Clang knows.
  expectCare(printed(oneTry("",
                            R"ir(
  %got = invoke i32 @work(i32 1) to label %end unwind label %dispatch
)ir",
                            "  ret i32 %a")),
             Care::None, 0);
}

TEST(SEHFaultCare, FreezeReusesTheNormalResultOfAnInvoke) {
  const auto Body = [](llvm::StringRef Argument) {
    return oneTry("",
                  (R"ir(
  %got = invoke i32 @work(i32 )ir" +
                   Argument + R"ir() to label %on unwind label %dispatch
on:
  %stable = freeze i32 %got
  br label %end
)ir")
                      .str(),
                  R"ir(
  %result = phi i32 [ %stable, %end ], [ 7, %handler ]
  ret i32 %result
)ir");
  };
  const std::string C = printed(Body("%a"));
  const llvm::StringRef Source(C);
  EXPECT_EQ(Source.count("work("), 1u) << C;
  EXPECT_TRUE(
      Source.split("__try {").second.split("__except").first.contains("work("))
      << C;
  EXPECT_TRUE(Source.contains("__except")) << C;
  // A normal-edge result does not make an unproved argument safe to pass.
  EXPECT_THROW(printed(Body("poison")), std::runtime_error);
}

TEST(SEHFaultCare, ACallBesideTheFaultDoesNotKeepTheValue) {
  // It leaves the value in a register that the code behind it uses anew.
  expectCare(printed(oneTry("",
                            R"ir(
  %got = invoke i32 @work(i32 1) to label %on unwind label %dispatch
on:
  %read = load volatile i32, ptr inttoptr (i64 16 to ptr), align 4
  br label %end
)ir",
                            "  ret i32 %a")),
             Care::Held, 1);
}

TEST(SEHFaultCare, AValueTheTryItselfReadsIsInMemory) {
  expectCare(printed(oneTry("",
                            R"ir(
  store volatile i32 %a, ptr inttoptr (i64 16 to ptr), align 4
  br label %end
)ir",
                            "  ret i32 %a")),
             Care::NotExpanded, 0);
  // Another one is not.
  expectCare(printed(oneTry("  %b = mul i32 %a, 7",
                            R"ir(
  store volatile i32 %a, ptr inttoptr (i64 16 to ptr), align 4
  br label %end
)ir",
                            "  ret i32 %b")),
             Care::Held, 1);
}

TEST(SEHFaultCare, WhatTheTryNamesInCIsInMemory) {
  // A call that stays gets it, a number is computed from it, or it tells
  // where to go on.
  for (llvm::StringRef Names : {R"ir(
  %got = invoke i32 @work(i32 %a) to label %on unwind label %dispatch
on:
)ir",
                                R"ir(
  %more = add i32 %a, 1
  store volatile i32 %more, ptr inttoptr (i64 32 to ptr), align 4
)ir",
                                R"ir(
  %positive = icmp sgt i32 %a, 0
  br i1 %positive, label %on, label %end
on:
)ir"})
    expectCare(printed(oneTry("", (Names + Faults).str(), "  ret i32 %a")),
               Care::NotExpanded, 0);
  // So is one that was computed before.
  expectCare(printed(oneTry("  %b = mul i32 %a, 7",
                            R"ir(
  store volatile i32 %b, ptr inttoptr (i64 16 to ptr), align 4
  br label %end
)ir",
                            "  ret i32 %b")),
             Care::NotExpanded, 0);
}

TEST(SEHFaultCare, WhatCPrintsElsewhereTheTryDoesNotName) {
  // Nothing reads the slot, and what the loop begins with is set before the
  // `__try`.
  for (llvm::StringRef Guarded : {R"ir(
  %most = call i32 @llvm.smax.i32(i32 %a, i32 3)
  store i32 %most, ptr %slot, align 4
  %read = load volatile i32, ptr inttoptr (i64 16 to ptr), align 4
  br label %end
)ir",
                                  R"ir(
  store i32 %a, ptr %slot, align 4
  %read = load volatile i32, ptr inttoptr (i64 16 to ptr), align 4
  br label %end
)ir",
                                  R"ir(
  %round = phi i32 [ %a, %entry ], [ %next, %body ]
  store volatile i32 %round, ptr inttoptr (i64 16 to ptr), align 4
  %next = add i32 %round, 1
  %again = icmp ne i32 %next, 9
  br i1 %again, label %body, label %end
)ir"})
    expectCare(printed(oneTry("  %slot = alloca i32, align 4", Guarded,
                              "  ret i32 %a")),
               Care::Held, 1);
}

TEST(SEHFaultCare, OnlyWhatTheHandlersWayReadsIsLost) {
  // It is read there first, or on the way that no fault takes.
  for (llvm::StringRef After : {R"ir(
  %late = load volatile i32, ptr inttoptr (i64 32 to ptr), align 4
  ret i32 %late
)ir",
                                R"ir(
  %result = phi i32 [ %a, %end ], [ 4, %handler ]
  ret i32 %result
)ir"})
    expectCare(printed(oneTry("", Faults, After)), Care::NotExpanded, 0);
}

TEST(SEHFaultCare, ATryAroundTakesTheFaultsBehindTheInnerOne) {
  // The inner one only calls. What faults stands behind it or behind its
  // `__except`, which enters the outer one again.
  for (const bool Handled : {false, true}) {
    const llvm::StringRef Quiet = "  %more = add i32 1, 2\n  br label %end\n";
    const std::string Guarded = (R"ir(
  invoke void @llvm.seh.try.begin() to label %inner unwind label %way
inner:
  %got = invoke i32 @work(i32 1) to label %done unwind label %way
done:
  invoke void @llvm.seh.try.end() to label %on unwind label %way
on:
)ir" + (Handled ? Quiet : Faults))
                                    .str();
    const std::string After =
        (R"ir(
  ret i32 %a
way:
  %choice = catchswitch within none [label %taken] unwind label %dispatch
taken:
  %entered = catchpad within %choice [ptr null]
  catchret from %entered to label %handled
handled:
  invoke void @llvm.seh.try.begin() to label %back unwind label %dispatch
back:
  store volatile i32 5, ptr )ir" +
         llvm::StringRef(Handled ? "inttoptr (i64 16 to ptr)" : "%own") +
         R"ir(, align 4
  br label %left
left:
  invoke void @llvm.seh.try.end() to label %after unwind label %dispatch
)ir")
            .str();
    const std::string C =
        printed(oneTry("  %own = alloca i32, align 4", Guarded, After));
    // The outer one has it, in each of its parts.
    expectCare(C, Care::Held, Handled ? 2 : 1);
    EXPECT_FALSE(llvm::StringRef(C)
                     .split("__neverd_seh_hold();")
                     .first.contains("work(1)"))
        << C;
  }
}

TEST(SEHFaultCare, OneTryThatNeedsAHoldIsEnough) {
  // Behind the first one's handler `a` is needed, and nothing behind the
  // second one's.
  expectCare(printed(oneTry("", Faults, R"ir(
  store volatile i32 %a, ptr @table, align 4
  invoke void @llvm.seh.try.begin() to label %second unwind label %way
second:
  %more = load volatile i32, ptr inttoptr (i64 32 to ptr), align 4
  invoke void @llvm.seh.try.end() to label %last unwind label %way
way:
  %choice = catchswitch within none [label %taken] unwind to caller
taken:
  %entered = catchpad within %choice [ptr null]
  catchret from %entered to label %last
last:
  ret i32 4
)ir")),
             Care::Held, 1);
}

TEST(SEHFaultCare, WhatClangExpandsIsNoCall) {
  // A routine it knows, also one an import's slot leads to, and assembly.
  for (llvm::StringRef Raises : {R"ir(
  %copy = call ptr @memcpy(ptr @table, ptr inttoptr (i64 16 to ptr), i64 8)
  br label %end
)ir",
                                 R"ir(
  %routine = load ptr, ptr @__imp_memcpy, align 8
  %copy = call ptr %routine(ptr @table, ptr inttoptr (i64 16 to ptr), i64 8)
  br label %end
)ir",
                                 R"ir(
  call void asm sideeffect "hlt", ""()
  br label %end
)ir"})
    expectCare(printed(oneTry("", Raises, "  ret i32 %a")), Care::Held, 1);
}

TEST(SEHFaultCare, TheRoutinesThatClangKnows) {
  for (llvm::StringRef Known :
       {"memcpy", "strlen", "__builtin_popcount", "_InterlockedExchange",
        "_BitScanForward64", "_setjmp"})
    EXPECT_TRUE(c_stub::isCompilerKnownRoutine(Known)) << Known.str();
  for (llvm::StringRef Other : {"", "work", "sub_140001000", "_purecall"})
    EXPECT_FALSE(c_stub::isCompilerKnownRoutine(Other)) << Other.str();
}

TEST(SEHFaultCare, NotEachInstructionRaises) {
  // A division does, but for one by a number that leaves a result, and no
  // access to a variable of the function.
  const auto Guarded = [](llvm::StringRef Of) {
    return (Of + R"ir(
  store volatile i32 %number, ptr %slot, align 4
  br label %end
)ir")
        .str();
  };
  for (const auto &[Of, Raises] :
       {std::pair("  %number = udiv i32 100, %b", true),
        std::pair("  %number = sdiv i32 %b, -1", true),
        std::pair("  %number = udiv i32 %b, 3", false),
        std::pair("  %number = load volatile i32, ptr %slot, align 4", false)})
    expectCare(printed(oneTry("  %slot = alloca i32, align 4\n"
                              "  %b = call i32 @work(i32 2)",
                              Guarded(Of), "  ret i32 %a")),
               Raises ? Care::Held : Care::None, Raises);
}

TEST(SEHFaultCare, WhereATerminationHandlerGoesOnIsNoExcept) {
  // It leaves by a jump into the function, which prints at its end.
  const std::string C = printed(R"ir(
define i32 @f(i32 %a) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %way
body:
  %read = load volatile i32, ptr inttoptr (i64 16 to ptr), align 4
  invoke void @llvm.seh.try.end() to label %after unwind label %way
way:
  %pad = cleanuppad within none []
  store volatile i32 9, ptr @table, align 4
  cleanupret from %pad unwind label %resume
resume:
  %switch = catchswitch within none [label %catch] unwind to caller, !neverd.source.handler-resume !0
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %after
after:
  ret i32 %a
}
!0 = !{i64 4096}
)ir");
  expectCare(C, Care::None, 0);
  EXPECT_TRUE(llvm::StringRef(C).contains("} __finally {")) << C;
  EXPECT_FALSE(llvm::StringRef(C).contains("__except")) << C;
}

TEST(SEHFaultCare, AnAddressNeededOnBothSidesIsSuchAValue) {
  const std::string Address = R"ir(
  %index = and i32 %a, 3
  %at = getelementptr [4 x i32], ptr @table, i32 0, i32 %index
  store i32 1, ptr %at, align 4
)ir";
  expectCare(printed(oneTry(Address, Faults, "  ret i32 4")), Care::Held, 1);
}

TEST(SEHFaultCare, ALoopInAHeldTryLeadsToTheHandlerEachRound) {
  const std::string C = printed(oneTry("", R"ir(
  br label %loop
loop:
  %read = load volatile i32, ptr inttoptr (i64 16 to ptr), align 4
  %more = icmp ne i32 %read, 0
  br i1 %more, label %loop, label %end
)ir",
                                       "  ret i32 %a"));
  expectCare(C, Care::Held, 1);
  EXPECT_EQ(llvm::StringRef(C).count("__neverd_seh_edge();"), 1u) << C;
}

TEST(SEHFaultCare, WhatTheHoldsMeanStandsBeforeTheDefinition) {
  // Once, and only where a definition has one.
  for (const auto &[TheArch, Held] :
       {std::pair(Arch::X64, true), std::pair(Arch::X64, false),
        std::pair(Arch::X86, true)}) {
    llvm::LLVMContext Context;
    const auto Module = parsed(
        Context, oneTry("", Faults, Held ? "  ret i32 %a" : "  ret i32 4"),
        TheArch);
    ASSERT_TRUE(Module);
    CEmitterOptions Options;
    Options.TheArch = TheArch;
    Options.Format = BinaryFormat::COFF;
    for (const bool Alone : {false, true}) {
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(
          LLVMCEmitter().emit(*Module, OS, Options, nullptr, nullptr,
                              Alone ? Module->getFunction("f") : nullptr));
      const llvm::StringRef C(Source);
      EXPECT_EQ(C.count(c_stub::SEHHoldSupport), Held ? 1u : 0u) << Source;
      // Nothing here is a call of a function that stands for an intrinsic.
      EXPECT_FALSE(C.contains("__neverd_seh_memcpy")) << Source;
      if (Held)
        EXPECT_LT(C.find(c_stub::SEHHoldSupport), C.find("__try {")) << Source;
    }
  }
}

TEST(SEHFaultCare, On32BitX86EveryHandlerNeedsTheHold) {
  // It gives its caller back the registers the runtime left it with, and only
  // a call that may enter it makes Clang save them.
  for (const char *Result : {"  ret i32 4", "  ret i32 %a"})
    expectCare(printed(oneTry("", Faults, Result), Arch::X86), Care::Held, 1);
  // Here there is one.
  expectCare(printed(oneTry("", R"ir(
  %got = invoke i32 @work(i32 1) to label %end unwind label %dispatch
)ir",
                            "  ret i32 %a"),
                     Arch::X86),
             Care::None, 0);
}

TEST(SEHFaultCare, On32BitX86TheCodeBehindATryIsStillInIt) {
  const std::string C = printed(oneTry("", Faults, R"ir(
  %more = load volatile i32, ptr inttoptr (i64 32 to ptr), align 4
  ret i32 %more
)ir"),
                                Arch::X86);
  expectCare(C, Care::Held, 1);
  EXPECT_EQ(llvm::StringRef(C).count("__neverd_seh_edge();"), 1u) << C;
  EXPECT_GT(C.find("__neverd_seh_edge();"), C.find("} __except")) << C;
}

TEST(SEHFaultCare, On32BitX86WhatATerminationHandlerRunsMayStillBeInItsTry) {
  // Clang may expand it behind its `__try`, and it is in that still.
  const std::string C = printed(R"ir(
define i32 @f(i32 %a) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %way
body:
  %read = load volatile i32, ptr inttoptr (i64 16 to ptr), align 4
  invoke void @llvm.seh.try.end() to label %after unwind label %way
way:
  %pad = cleanuppad within none [i8 1, ptr null]
  %got = call i32 @work(i32 1) [ "funclet"(token %pad) ]
  cleanupret from %pad unwind to caller
after:
  %more = load volatile i32, ptr inttoptr (i64 32 to ptr), align 4
  ret i32 %more
}
)ir",
                                Arch::X86);
  EXPECT_FALSE(llvm::StringRef(C).contains("__neverd_seh_held")) << C;
  EXPECT_EQ(llvm::StringRef(C).count("__neverd_seh_hold();"), 1u) << C;
  EXPECT_GT(C.find("__neverd_seh_hold();"), C.find("} __finally {")) << C;
}

// --- The storage of a frame that Clang may not realign ---

/// `f` with a frame that a `__try` does something \p With, whose address %slot
/// is. The `__try` ends in a `__finally` or, with \p Handles, in an `__except`.
/// Behind it the function reads the word at %slot.
std::string framed(bool Handles, Arch TheArch,
                   llvm::StringRef With = "  call void @fill(ptr %frame)",
                   llvm::StringRef Alignment = "16") {
  return printed((R"ir(
declare void @fill(ptr)
define i32 @f(i32 %a) personality ptr @__C_specific_handler {
entry:
  %frame = alloca [32 x i8], align )ir" +
                  Alignment + R"ir(
  %slot = getelementptr i8, ptr %frame, i64 8
  invoke void @llvm.seh.try.begin() to label %body unwind label %way
body:
)ir" + With + R"ir(
  invoke void @llvm.seh.try.end() to label %after unwind label %way
way:
)ir" +
                  llvm::StringRef(Handles ? R"ir(
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %after
)ir"
                                          : R"ir(
  %pad = cleanuppad within none [i8 1, ptr null]
  store volatile i32 9, ptr @table, align 4
  cleanupret from %pad unwind to caller
)ir") + R"ir(
after:
  %read = load i32, ptr %slot, align 4
  ret i32 %read
}
)ir")
                     .str(),
                 TheArch);
}

/// Whether \p C aligns the storage of its frame inside a larger one.
bool alignsByHand(llvm::StringRef C) {
  const bool Aligns = C.contains("uint8_t __neverd_frame[");
  // Then it reaches the storage by a pointer only, and no compiler that has
  // no such funclets gets another alignment.
  EXPECT_EQ(C.count("_Alignas(16)"), 1u) << C.str();
  EXPECT_EQ(C.contains(" + 15) & ~(uintptr_t)15)"), Aligns) << C.str();
  return Aligns;
}

TEST(SEHFrameAlignment, On32BitX86ATerminationHandlerHasItDoneByHand) {
  EXPECT_TRUE(alignsByHand(framed(/*Handles=*/false, Arch::X86)));
  EXPECT_FALSE(alignsByHand(framed(/*Handles=*/true, Arch::X86)));
  EXPECT_FALSE(alignsByHand(framed(/*Handles=*/false, Arch::X64)));
  // Nothing has to do it for what the stack aligns.
  EXPECT_FALSE(llvm::StringRef(framed(false, Arch::X86,
                                      "  call void @fill(ptr %frame)", "4"))
                   .contains("__neverd_frame"));
}

TEST(SEHFrameAlignment, On32BitX86StorageWithoutMembersHasItToo) {
  // The word at %slot is read as more than what is stored there.
  const std::string C = framed(/*Handles=*/false, Arch::X86,
                               "  store volatile i8 5, ptr %slot, align 4");
  EXPECT_TRUE(alignsByHand(C)) << C;
  EXPECT_TRUE(llvm::StringRef(C).contains("uint8_t __neverd_frame[32 + 15];"))
      << C;
}

TEST(SEHFrameAlignment, OnlyStorageThatTheBodyNamesIsThere) {
  // A word of its own is a variable of its own.
  for (const Arch TheArch : {Arch::X86, Arch::X64}) {
    const std::string C =
        framed(/*Handles=*/false, TheArch, "  store i32 5, ptr %slot, align 4");
    EXPECT_FALSE(llvm::StringRef(C).contains("frame")) << C;
    EXPECT_FALSE(llvm::StringRef(C).contains("_Alignas")) << C;
  }
}

TEST(SEHFrameAlignment, On32BitX86ACxxCleanupIsNoTerminationHandler) {
  const std::string C = printed(R"ir(
declare i32 @__CxxFrameHandler3(...)
declare void @fill(ptr)
declare void @destroy(ptr)
define i32 @f(i32 %a) personality ptr @__CxxFrameHandler3 {
entry:
  %frame = alloca [32 x i8], align 16
  invoke void @fill(ptr %frame) to label %after unwind label %way
way:
  %pad = cleanuppad within none []
  call void @destroy(ptr %frame) [ "funclet"(token %pad) ]
  cleanupret from %pad unwind to caller
after:
  ret i32 4
}
)ir",
                                Arch::X86);
  EXPECT_FALSE(alignsByHand(C)) << C;
}

TEST(SEHFrameAlignment, On32BitX86AWaitInAHandlersTryKeepsValuesInMemory) {
  // The exception it raises leaves a value of the x87 unit behind, too.
  const std::string C = printed(R"ir(
declare void @llvm.x86.fwait()
define i32 @f(i32 %a) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %way
body:
  %got = invoke i32 @work(i32 1) to label %end unwind label %way
end:
  invoke void @llvm.seh.try.end() to label %after unwind label %way
way:
  %pad = cleanuppad within none [i8 1, ptr null]
  invoke void @llvm.seh.try.begin() [ "funclet"(token %pad) ]
      to label %inside unwind label %inner
inside:
  call void @llvm.x86.fwait() [ "funclet"(token %pad) ]
  invoke void @llvm.seh.try.end() [ "funclet"(token %pad) ]
      to label %done unwind label %inner
done:
  cleanupret from %pad unwind to caller
inner:
  %nested = cleanuppad within %pad [i8 1, ptr null]
  store volatile i32 9, ptr @table, align 4
  cleanupret from %nested unwind to caller
after:
  ret i32 %a
}
)ir",
                                Arch::X86);
  EXPECT_TRUE(llvm::StringRef(C).contains("optnone")) << C;
}

// --- What HighC prints before such a definition ---

using HighBody = high_body::Function;
using high_body::number;
using high_body::plus;

/// The definition of \p Name in \p Source with the words before it.
std::string definitionIn(const std::string &Source,
                         llvm::StringRef Name = "f") {
  const size_t Opening = Source.find((" " + Name + "(").str());
  const size_t End = Source.find("\n}\n", Opening);
  if (Opening == std::string::npos || End == std::string::npos) {
    ADD_FAILURE() << Source;
    return {};
  }
  const size_t Before = Source.rfind("\n\n", Opening);
  const size_t Start = Before == std::string::npos ? 0 : Before;
  return Source.substr(Start, End - Start);
}

/// The definition of `f`, whose guarded code is \p Guarded. It returns
/// \p Result behind the `__try`.
std::string highDefinition(HighBody Guarded, ExprPtr Result,
                           Arch TheArch = Arch::X64) {
  HighBody F;
  F.tries(std::move(Guarded), number(1),
          HighBody().store(number(0x2000), number(9, 4)))
      .returns(std::move(Result));
  return definitionIn(F.source(TheArch));
}

/// Guarded code that a bad pointer in `b` faults.
HighBody readsThroughB() {
  HighBody Guarded;
  Guarded.store(HighBody::parameter(1), number(5, 4));
  return Guarded;
}

TEST(SEHFaultCareHighC, AValueReadBehindAFaultIsHeld) {
  expectCare(highDefinition(readsThroughB(), HighBody::parameter(0)),
             Care::Held, 1);
}

TEST(SEHFaultCareHighC, AValueTheTryItselfReadsIsInMemory) {
  expectCare(highDefinition(readsThroughB(), HighBody::parameter(1)),
             Care::NotExpanded, 0);
  expectCare(highDefinition(readsThroughB(), number(4)), Care::NotExpanded, 0);
}

TEST(SEHFaultCareHighC, OnlyWhatFaultsByItselfNeedsCare) {
  HighBody Calls;
  Calls.call("work", {number(1)});
  expectCare(highDefinition(Calls, HighBody::parameter(0)), Care::None, 0);
  // It is no way to the handler for the fault behind it.
  Calls.store(HighBody::parameter(1), number(5, 4));
  expectCare(highDefinition(Calls, HighBody::parameter(0)), Care::Held, 1);
}

TEST(SEHFaultCareHighC, AnArgumentThatFaultsIsNoCall) {
  HighBody Calls;
  Calls.call("work", {HighBody::load(HighBody::parameter(1))});
  expectCare(highDefinition(Calls, HighBody::parameter(0)), Care::Held, 1);
}

TEST(SEHFaultCareHighC, WhatClangExpandsIsNoCall) {
  // A routine it knows, also one called through an import's slot, and an
  // instruction that prints as a call.
  for (const bool ThroughASlot : {false, true}) {
    const ExprPtr Copy = HighBody::called(
        "memcpy", {number(0x2000), HighBody::parameter(1), number(8)});
    Copy->IsIndirectCall = ThroughASlot;
    expectCare(highDefinition(HighBody().does(Copy), HighBody::parameter(0)),
               Care::Held, 1);
  }
  const ExprPtr Halt = HighBody::called("__halt", {}, NdType::makeVoid());
  Halt->IntrinsicId = Intrinsic::Hlt;
  expectCare(highDefinition(HighBody().does(Halt), HighBody::parameter(0)),
             Care::Held, 1);
}

/// A statement of \p Kind with a test that only calls.
HighStmt around(StmtKind Kind, HighBody Body, HighBody Else = {}) {
  HighStmt S;
  S.Kind = Kind;
  S.Cond = HighBody::called("work", {number(1)});
  S.Body = std::move(Body.F.Body);
  S.ElseBody = std::move(Else.F.Body);
  return S;
}

HighBody onlyCalls() {
  HighBody Guarded;
  Guarded.call("work", {number(2)});
  return Guarded;
}

TEST(SEHFaultCareHighC, AFaultAnywhereInTheTryCounts) {
  std::vector<HighStmt> Statements{
      around(StmtKind::If, readsThroughB()),
      around(StmtKind::IfElse, onlyCalls(), readsThroughB()),
      around(StmtKind::While, readsThroughB())};
  for (const bool ByDefault : {false, true}) {
    HighStmt &Choice = Statements.emplace_back();
    Choice.Kind = StmtKind::Switch;
    Choice.SwitchExpr = HighBody::called("work", {number(1)});
    Choice.Cases.push_back(
        {3, (ByDefault ? onlyCalls() : readsThroughB()).F.Body});
    Choice.DefaultBody = (ByDefault ? readsThroughB() : onlyCalls()).F.Body;
  }
  HighBody Handles;
  Handles.tries(onlyCalls(), number(1), readsThroughB());
  HighEHClause &Clause = Handles.F.Body.front().EHClauses.front();
  Clause.HandlerVA = 0x1100;
  Statements.push_back(Handles.F.Body.front());
  for (const HighStmt &S : Statements)
    expectCare(highDefinition(HighBody().add(S), HighBody::parameter(0)),
               Care::Held, 1);
  // What a `__finally` runs is a function of its own, and its call stays.
  Clause.Kind = HighEHClauseKind::SEHFinally;
  Clause.FilterValue = nullptr;
  expectCare(highDefinition(Handles, HighBody::parameter(0)), Care::None, 0);
}

/// The number the stack pointer has at the entry of 64-bit code.
ExprPtr entryStack() {
  return HighBody::variable(MedVar::Reg, 4,
                            getTargetRegInfo(Arch::X64).StackPointer);
}

TEST(SEHFaultCareHighC, TheFrameIsAlwaysThere) {
  const ExprPtr At = plus(entryStack(), number(static_cast<uint64_t>(-40)));
  HighBody F;
  F.F.FrameSize = 56;
  F.tries(HighBody().store(At, number(5)), number(1),
          HighBody().store(number(0x2000), number(9, 4)))
      .returns(HighBody::load(At));
  expectCare(definitionIn(F.source()), Care::None, 0);
}

TEST(SEHFaultCareHighC, AValueThatPrintsAtItsUseIsComputedThere) {
  const auto Value = [] { return HighBody::variable(MedVar::Temp, 5); };
  // An element, or a member that a register without a definition stands for.
  const ExprPtr Copy = HighBody::variable(MedVar::Reg, 9);
  Copy->Var.SSAVer = 1;
  const TypeRef Pair = NdType::makeNamedRecord("pair", 16);
  Pair->FieldDisplayNames = {"low", "high"};
  Pair->FieldDisplayOffsets = {0, 8};
  Pair->FieldDisplayTypes = {high_body::Word, high_body::Word};
  for (const bool Member : {false, true}) {
    HighBody F;
    const TypeRef Pointer = F.F.Params[1].Type =
        NdType::makePtr(Member ? Pair : high_body::Word);
    const ExprPtr Index =
        HighBody::step(NdOp::INT_MULT, HighBody::parameter(0), number(8));
    F.tries(HighBody()
                .set(Value(),
                     HighBody::load(
                         plus(HighBody::variable(MedVar::Param, 1, 0, Pointer),
                              Member ? number(8) : Index)))
                .call("work", {Member ? Copy : Value()}),
            number(1), HighBody().store(number(0x2000), number(9, 4)))
        .returns(HighBody::parameter(0));
    const std::string C = definitionIn(F.source());
    EXPECT_TRUE(
        llvm::StringRef(C).contains(Member ? "work(b->high)" : "work(b[a])"))
        << C;
    expectCare(C, Member ? Care::Held : Care::NotExpanded, Member);
  }
}

TEST(SEHFaultCareHighC, ACallThatPrintsInTheTestBehindItIsMadeThere) {
  // The compiler expands this one, and then it is no way to the handler.
  const ExprPtr Length = HighBody::variable(MedVar::Temp, 5);
  HighStmt Tests;
  Tests.Kind = StmtKind::If;
  Tests.Cond = Length;
  Tests.Body = onlyCalls().F.Body;
  HighBody Guarded;
  Guarded.set(Length, HighBody::called("strlen", {HighBody::parameter(1)}))
      .add(Tests);
  const std::string C =
      highDefinition(std::move(Guarded), HighBody::parameter(0));
  EXPECT_TRUE(llvm::StringRef(C).contains("if (strlen(")) << C;
  expectCare(C, Care::Held, 1);
}

TEST(SEHFaultCareHighC, WhatPrintsNoTryNeedsNothing) {
  HighBody F;
  F.tries(readsThroughB(), number(1), HighBody())
      .tries(onlyCalls(), number(1), HighBody())
      .returns(HighBody::parameter(0));
  F.F.Body[0].EHIsReducible = false;
  F.F.Body[0].EHClauses.front().HandlerVA = 0x1100;
  F.F.Body[1].EHClauses.front().HandlerVA = 0x1200;
  expectCare(definitionIn(F.source()), Care::None, 0);
}

TEST(SEHFaultCareHighC, ANumberNeededOnBothSidesIsSuchAValue) {
  // No instruction holds it, so one register may do for both.
  const auto Wide = [] { return number(0x123456789ABCDEF0); };
  HighBody F;
  F.store(number(0x2000), Wide())
      .tries(readsThroughB(), number(1), HighBody())
      .store(number(0x2008), Wide())
      .returns(number(4));
  expectCare(definitionIn(F.source()), Care::Held, 1);
}

/// The exception code as the handler at \p Handler reads it.
ExprPtr exceptionCode(va_t Handler) {
  auto Code =
      HighBody::variable(MedVar::SEHExceptionCode, MedVar::SEHExceptionCodeId,
                         0, NdType::makeInt(4, false));
  Code->Var.ConstVal = Handler;
  Code->Var.SSAVer = 1;
  return Code;
}

TEST(SEHFaultCareHighC, TheExceptionCodeIsTheHandlersOwn) {
  // Nothing brings it to the handler, whose first statement asks for it.
  const auto Result = [] { return HighBody::variable(MedVar::Temp, 5); };
  HighBody F;
  F.tries(readsThroughB().set(Result(), number(3)), number(1),
          HighBody().set(Result(), exceptionCode(0x1100)))
      .returns(Result());
  F.F.Body.front().EHClauses.front().HandlerVA = 0x1100;
  const std::string C = definitionIn(F.source());
  EXPECT_TRUE(llvm::StringRef(C).contains("= GetExceptionCode();")) << C;
  expectCare(C, Care::NotExpanded, 0);
}

/// `f` with two `__try`s one behind the other. The second one's guarded code
/// is \p Guarded and its handler \p Handler.
std::string twoTries(HighBody Guarded, HighBody Handler, ExprPtr Result) {
  HighBody F;
  F.tries(readsThroughB(), number(1), HighBody())
      .tries(std::move(Guarded), number(1), std::move(Handler))
      .returns(std::move(Result));
  F.F.Body[0].EHClauses.front().HandlerVA = 0x1100;
  F.F.Body[1].EHClauses.front().HandlerVA = 0x1200;
  return definitionIn(F.source());
}

TEST(SEHFaultCareHighC, AHandlerFurtherOnNeedsItsValuesOverEveryFault) {
  // The first one's handler goes on to the second `__try`, whose handler reads
  // `a`.
  expectCare(twoTries(readsThroughB(),
                      HighBody().store(number(0x2000), HighBody::parameter(0)),
                      number(4)),
             Care::Held, 2);
  expectCare(twoTries(readsThroughB(),
                      HighBody().store(number(0x2000), number(9, 4)),
                      number(4)),
             Care::NotExpanded, 0);
}

TEST(SEHFaultCareHighC, AnExceptionCodeFurtherOnIsNoValueFromBefore) {
  // Whichever way leads to the second handler, it sets the code itself.
  expectCare(twoTries(readsThroughB(),
                      HighBody().store(number(0x2000), exceptionCode(0x1200)),
                      number(4)),
             Care::NotExpanded, 0);
}

TEST(SEHFaultCareHighC, AnAssignmentThatFaultsLeavesTheOldValue) {
  // What the second `__try` assigns is in memory for it, but the first one's
  // handler still brings the old value there.
  const auto Value = [] { return HighBody::variable(MedVar::Temp, 5); };
  HighBody F;
  F.set(Value(), HighBody::load(HighBody::parameter(0)))
      .tries(readsThroughB(), number(1), HighBody())
      .tries(HighBody().set(Value(), HighBody::load(HighBody::parameter(1))),
             number(1), HighBody())
      .returns(Value());
  F.F.Body[1].EHClauses.front().HandlerVA = 0x1100;
  F.F.Body[2].EHClauses.front().HandlerVA = 0x1200;
  const std::string C = definitionIn(F.source());
  expectCare(C, Care::Held, 1);
  EXPECT_LT(C.find("__neverd_seh_hold();"), C.find("} __except")) << C;
}

TEST(SEHFaultCareHighC, ATryAroundTakesTheFaultsBehindTheInnerHandler) {
  HighBody Outer;
  Outer.tries(readsThroughB(), number(1), HighBody())
      .store(HighBody::parameter(1), number(7, 4));
  HighBody F;
  F.tries(std::move(Outer), number(1),
          HighBody().store(number(0x2000), HighBody::parameter(0)))
      .returns(number(4));
  F.F.Body.front().EHClauses.front().HandlerVA = 0x1200;
  F.F.Body.front().Body.front().EHClauses.front().HandlerVA = 0x1100;
  expectCare(definitionIn(F.source()), Care::Held, 2);
}

TEST(SEHFaultCareHighC, ALeaveGoesOnBehindItsTry) {
  // `__try { __try { fault } __except (1) { } __leave; } __finally { ... }`,
  // where nothing names the place the jump goes to.
  HighBody Outer;
  Outer.tries(readsThroughB(), number(1), HighBody());
  HighStmt Leave;
  Leave.Kind = StmtKind::Goto;
  Leave.LeavesTry = true;
  Outer.add(Leave);
  HighBody F;
  F.tries(std::move(Outer), nullptr,
          HighBody().store(number(0x2000), number(9, 4)))
      .returns(HighBody::parameter(0));
  F.F.Body.front().EHClauses.front().Kind = HighEHClauseKind::SEHFinally;
  const std::string C = definitionIn(F.source());
  EXPECT_FALSE(llvm::StringRef(C).contains("optnone")) << C;
  EXPECT_EQ(llvm::StringRef(C).count("__neverd_seh_hold();"), 1u) << C;
  EXPECT_TRUE(llvm::StringRef(C).contains("__leave;")) << C;
}

TEST(SEHFaultCareHighC, ALeaveGoesOnBehindItsTryFromAnywhereInIt) {
  // Not behind the block it is in, nor behind a `__try` further on: `a` is the
  // result behind its own, and 4 behind those.
  for (const bool InABlock : {false, true}) {
    HighStmt Leave;
    Leave.Kind = StmtKind::Goto;
    Leave.LeavesTry = true;
    if (InABlock) {
      HighStmt Block;
      Block.Kind = StmtKind::Block;
      Block.Body = {Leave};
      Leave = Block;
    }
    HighBody Outer;
    Outer.tries(readsThroughB(), number(1), HighBody())
        .add(Leave)
        .tries(onlyCalls(), number(1), HighBody())
        .returns(number(4));
    Outer.F.Body[0].EHClauses.front().HandlerVA = 0x1100;
    Outer.F.Body[2].EHClauses.front().HandlerVA = 0x1200;
    HighBody F;
    F.tries(std::move(Outer), nullptr,
            HighBody().store(number(0x2000), number(9, 4)))
        .returns(HighBody::parameter(0));
    F.F.Body.front().EHClauses.front().Kind = HighEHClauseKind::SEHFinally;
    expectCare(definitionIn(F.source()), Care::Held, 1);
  }
}

TEST(SEHFaultCareHighC, ALoopInAHeldTryLeadsToTheHandlerEachRound) {
  HighBody Loops;
  Loops.loops(HighBody::load(HighBody::parameter(1)),
              HighBody().store(number(0x2000), number(1, 4)));
  const std::string C = highDefinition(Loops, HighBody::parameter(0));
  expectCare(C, Care::Held, 1);
  EXPECT_TRUE(
      llvm::StringRef(C).contains(") {\n            __neverd_seh_edge();\n"))
      << C;
}

TEST(SEHFaultCareHighC, EachDefinitionOfAUnitHasNeedsOfItsOwn) {
  // The first one needs a hold, the second one only not to be expanded, and
  // the third one has no `__try`, whether one writer prints them or several.
  std::vector<HighFunc> Funcs;
  for (const char *Name : {"first", "second", "third"}) {
    HighBody F;
    F.F.Name = Name;
    F.F.Entry = 0x1000 * (Funcs.size() + 1);
    if (Funcs.size() < 2)
      F.tries(readsThroughB(), number(1), HighBody());
    F.returns(Funcs.empty() ? HighBody::parameter(0) : number(4));
    Funcs.push_back(std::move(F.F));
  }
  for (const bool Several : {false, true}) {
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    std::vector<CEmitterOptions::RefusedDefinition> Refused;
    if (Several)
      Options.RefusedDefinitions = &Refused;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit(Funcs, OS, Options));
    EXPECT_TRUE(Refused.empty());
    expectCare(definitionIn(Source, "first"), Care::Held, 1);
    expectCare(definitionIn(Source, "second"), Care::NotExpanded, 0);
    expectCare(definitionIn(Source, "third"), Care::None, 0);
    // What the hold is made of stands once before the first.
    const llvm::StringRef C(Source);
    EXPECT_EQ(C.count(c_stub::SEHHoldSupport), 1u) << Source;
    EXPECT_LT(C.find(c_stub::SEHHoldSupport), C.find(" first(")) << Source;
  }
}

/// Whether \p F, which has a `__try` with a hold, prints as a definition that
/// Clang compiles with general registers alone.
bool usesGeneralRegisters(const HighBody &F, Arch TheArch = Arch::X64) {
  const std::string C = definitionIn(F.source(TheArch));
  EXPECT_TRUE(llvm::StringRef(C).contains("__neverd_seh_held")) << C;
  return llvm::StringRef(C).contains(
      "__neverd_seh_held __neverd_seh_general\n");
}

/// `f` with a `__try` that needs a hold and calls \p Called before it.
HighBody heldBehind(ExprPtr Called) {
  HighBody F;
  F.does(std::move(Called))
      .tries(readsThroughB(), number(1), HighBody())
      .returns(HighBody::parameter(0));
  return F;
}

TEST(SEHFaultCareHighC, WhatNeedsAVectorRegisterPrintsWithout) {
  const auto Double = NdType::makeFloat(8);
  const auto Wide = NdType::makeInt(16, false);
  const auto Calls = [](TypeRef Result) {
    return HighBody::called("work", {number(1)}, std::move(Result));
  };
  EXPECT_TRUE(usesGeneralRegisters(heldBehind(Calls(NdType::makeInt(8)))));
  // A result wider than a register comes in one, as a number does.
  EXPECT_FALSE(usesGeneralRegisters(heldBehind(Calls(Double))));
  EXPECT_FALSE(usesGeneralRegisters(heldBehind(Calls(Wide))));
  HighBody Returns = heldBehind(Calls(NdType::makeInt(8)));
  Returns.F.ReturnType = Wide;
  EXPECT_FALSE(usesGeneralRegisters(Returns));
  HighBody Takes = heldBehind(Calls(NdType::makeInt(8)));
  Takes.F.Params.push_back(Takes.F.Params.back());
  Takes.F.Params.back().Name = "c";
  Takes.F.Params.back().Type = Double;
  EXPECT_FALSE(usesGeneralRegisters(Takes));
  // So does what a routine takes, which only its declaration tells.
  for (const bool Taken : {false, true}) {
    const ExprPtr Declared = Calls(NdType::makeInt(8));
    auto Hint = std::make_shared<SourceCallTypeHint>();
    Hint->Signature.ReturnType = Taken ? NdType::makeInt(8) : Double;
    auto &Parameter = Hint->Signature.Parameters.emplace_back();
    Parameter.Type = Taken ? Double : NdType::makeInt(8);
    Declared->SourceCallHint = Hint;
    EXPECT_FALSE(usesGeneralRegisters(heldBehind(Declared))) << Taken;
  }
  // Only on x64 does the compiler save the vector registers for a hold.
  EXPECT_FALSE(usesGeneralRegisters(heldBehind(Calls(NdType::makeInt(8))),
                                    Arch::AArch64));
}

TEST(SEHFaultCareHighC, ANamedObjectTellsItsTypeNowhereElse) {
  struct Objects : NullDebugContext {
    TypeRef Type;
    std::optional<DataObjectSym> resolveDataObject(va_t Addr) const override {
      if (Addr != 0x2000 && Addr != 0x2010)
        return std::nullopt;
      return DataObjectSym{Addr == 0x2000 ? "rate" : "former", Addr, Type->Size,
                           false, Type};
    }
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Segment &Data = Image.Segments.emplace_back();
  Data.VA = 0x2000;
  Data.Size = 0x20;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.resize(Data.Size);
  // A routine divides what is wider than a register, and returns it in one.
  const auto Print = [&](const TypeRef &Type, bool Divides) {
    Objects Named;
    Named.Type = Type;
    ExprPtr Value = HighBody::load(number(0x2000), Type);
    if (Divides)
      Value = HighBody::step(NdOp::INT_DIV, Value, number(3, Type->Size), Type);
    HighBody F;
    F.Debug = &Named;
    F.Image = &Image;
    F.store(number(0x2010), Value)
        .tries(readsThroughB(), number(1), HighBody())
        .returns(HighBody::parameter(0));
    const std::string C = definitionIn(F.source());
    EXPECT_TRUE(llvm::StringRef(C).contains(Divides ? "former = rate / "
                                                    : "former = rate;"))
        << C;
    return usesGeneralRegisters(F);
  };
  EXPECT_FALSE(Print(NdType::makeFloat(8), false));
  EXPECT_TRUE(Print(NdType::makeInt(8, false), false));
  EXPECT_TRUE(Print(NdType::makeInt(8, false), true));
  EXPECT_TRUE(Print(NdType::makeInt(16, false), false));
  EXPECT_FALSE(Print(NdType::makeInt(16, false), true));
}

TEST(SEHFaultCareHighC, ARoutineOfTheProgramStaysWhateverItsName) {
  // `_work` might be a name of the compiler's own, but this one is called.
  HighBody Guarded = readsThroughB();
  Guarded.call("_work", {number(1)}).returns(number(7));
  HighBody F;
  F.tries(std::move(Guarded), number(1), HighBody())
      .returns(HighBody::parameter(0));
  EXPECT_TRUE(usesGeneralRegisters(F));
  // So the return behind it needs no way of its own to the handler.
  const std::string C = definitionIn(F.source());
  EXPECT_FALSE(llvm::StringRef(C).contains("__neverd_seh_edge")) << C;
}

TEST(SEHFaultCareHighC, WhatAHoldAddsMovesTheRecordedPlaces) {
  // One render proves them by marks in its text, the other one counts bytes.
  HighBody Guarded = readsThroughB();
  Guarded
      .loops(HighBody::load(HighBody::parameter(1)),
             HighBody().store(number(0x2000), number(1, 4)))
      .returns(number(7));
  HighBody F;
  F.tries(std::move(Guarded), number(1),
          HighBody().store(number(0x2000), number(9, 4)))
      .store(HighBody::parameter(1), number(6, 4))
      .returns(HighBody::parameter(0));
  HighSourceMap Sources;
  const std::function<void(std::vector<HighStmt> &)> Place =
      [&](std::vector<HighStmt> &List) {
        for (HighStmt &S : List) {
          S.Addr = 0x1010 + Sources.size();
          Sources.push_back(
              {0x1000, {S.Addr, 0}, {}, HighSourceKind::Statement, S.Kind});
          Place(S.Body);
          for (std::vector<HighStmt> &Clause : S.EHClauseBodies)
            Place(Clause);
        }
      };
  Place(F.F.Body);
  F.F.Body.front().EHClauses.front().HandlerVA =
      F.F.Body.front().EHClauseBodies.front().front().Addr;
  for (const Arch TheArch : {Arch::X64, Arch::X86}) {
    CSourceMap Counted, Marked;
    const std::vector<sigs::LibraryRecognition> Library(1);
    Marked.Recognitions = &Library;
    std::string Texts[2];
    for (CSourceMap *Map : {&Counted, &Marked}) {
      Map->HighSources = &Sources;
      CEmitterOptions Options;
      Options.TheArch = TheArch;
      Options.Format = BinaryFormat::COFF;
      Options.SourceMap = Map;
      llvm::raw_string_ostream OS(Texts[Map == &Marked]);
      ASSERT_TRUE(HighCEmitter().emit({F.F}, OS, Options));
    }
    EXPECT_EQ(Texts[0], Texts[1]);
    EXPECT_TRUE(llvm::StringRef(Texts[0]).contains("__neverd_seh_edge();"));
    ASSERT_EQ(Counted.Anchors.size(), Sources.size()) << Texts[0];
    ASSERT_EQ(Marked.Anchors.size(), Sources.size()) << Texts[0];
    for (size_t I = 0; I < Sources.size(); ++I)
      EXPECT_EQ(Counted.Anchors[I].Span, Marked.Anchors[I].Span)
          << I << " in " << Texts[0];
  }
}

TEST(SEHFaultCareHighC, On32BitX86EveryHandlerNeedsTheHold) {
  for (const ExprPtr &Result : {number(4), HighBody::parameter(0)})
    expectCare(highDefinition(readsThroughB(), Result, Arch::X86), Care::Held,
               1);
  HighBody Calls;
  Calls.call("work", {number(1)});
  expectCare(highDefinition(Calls, HighBody::parameter(0), Arch::X86),
             Care::None, 0);
  // A `__finally` enters no handler. What it runs may be expanded behind its
  // `__try`, and is in it still.
  HighBody F;
  F.tries(readsThroughB(), nullptr, HighBody().call("work", {number(1)}))
      .store(HighBody::parameter(1), number(7, 4))
      .returns(HighBody::parameter(0));
  F.F.Body.front().EHClauses.front().Kind = HighEHClauseKind::SEHFinally;
  const std::string C = definitionIn(F.source(Arch::X86));
  EXPECT_FALSE(llvm::StringRef(C).contains("__neverd_seh_held")) << C;
  EXPECT_EQ(llvm::StringRef(C).count("__neverd_seh_hold();"), 1u) << C;
  EXPECT_GT(C.find("__neverd_seh_hold();"), C.find("} __finally {")) << C;
}

TEST(SEHFaultCareHighC, On32BitX86TheNumberOfTheTryIsKeptRight) {
  // Behind a `__try` the code is still in it, and in one a copy is no call.
  HighBody Copies;
  Copies.call("memcpy", {number(0x2000), HighBody::parameter(1), number(8)})
      .store(HighBody::parameter(1), number(5, 4));
  HighBody F;
  F.tries(std::move(Copies), number(1),
          HighBody().store(number(0x2000), number(9, 4)))
      .store(HighBody::parameter(1), number(7, 4))
      .returns(number(4));
  const std::string C = definitionIn(F.source(Arch::X86));
  expectCare(C, Care::Held, 1);
  EXPECT_TRUE(llvm::StringRef(C).contains(" __neverd_seh_memcpy(")) << C;
  EXPECT_EQ(llvm::StringRef(C).count("__neverd_seh_edge();"), 1u) << C;
  EXPECT_GT(C.find("__neverd_seh_edge();"), C.find("} __except")) << C;
  const std::string Wide = definitionIn(F.source(Arch::X64));
  EXPECT_TRUE(llvm::StringRef(Wide).contains(" memcpy(")) << Wide;
  EXPECT_FALSE(llvm::StringRef(Wide).contains("__neverd_seh_edge")) << Wide;
}

TEST(SEHFaultCareHighC, On32BitX86ATerminationHandlerAlignsItsFrameByHand) {
  // A callee gets the address of a member, or the function only computes a
  // number from where its frame lies.
  for (const bool Member : {true, false})
    for (const Arch TheArch : {Arch::X86, Arch::X64})
      for (const auto Kind :
           {HighEHClauseKind::SEHFinally, HighEHClauseKind::SEHExcept}) {
        const TargetRegInfo TRI = getTargetRegInfo(TheArch);
        const uint16_t Bytes = TRI.PointerSize;
        const ExprPtr Entry = HighBody::variable(
            MedVar::Reg, 4, TRI.StackPointer, NdType::makeInt(Bytes, false));
        const ExprPtr At =
            plus(Entry, number(static_cast<uint64_t>(-40), Bytes));
        HighBody F;
        F.F.FrameSize = 56;
        F.tries(HighBody().call("fill", {Member ? At : number(1)}), number(1),
                HighBody().call("work", {number(1)}))
            .returns(Member ? number(4) : plus(Entry, HighBody::parameter(1)));
        HighEHClause &Clause = F.F.Body.front().EHClauses.front();
        Clause.Kind = Kind;
        if (Kind == HighEHClauseKind::SEHFinally)
          Clause.FilterValue = nullptr;
        const std::string C = definitionIn(F.source(TheArch));
        EXPECT_EQ(alignsByHand(C),
                  TheArch == Arch::X86 && Kind == HighEHClauseKind::SEHFinally)
            << C;
        EXPECT_EQ(llvm::StringRef(C).contains("struct frame_1000 {"), Member)
            << C;
      }
}

// --- The blocks a `__try` holds ---

/// Whether \p Needle stands in the body of a `__try` of \p C.
bool standsInATry(llvm::StringRef C, llvm::StringRef Needle) {
  const size_t At = C.find(Needle);
  if (At == llvm::StringRef::npos)
    return false;
  const llvm::StringRef Before = C.substr(0, At);
  return Before.count("__try {") >
         Before.count("} __except") + Before.count("} __finally");
}

/// `f` with one `__try` that calls work(1) where \p a is zero, in a block
/// laid out before the range's end marker or, as an optimizer may move it,
/// behind it. \p InALoop runs the `__try` again while the table's first word
/// is zero.
std::string coldCall(bool BehindTheEnd, bool InALoop) {
  const std::string Raise = R"ir(
raise:
  %got = invoke i32 @work(i32 1) to label %never unwind label %dispatch
never:
  unreachable
)ir";
  const std::string End = R"ir(
end:
  invoke void @llvm.seh.try.end() to label %after unwind label %dispatch
)ir";
  const std::string After = InALoop ? R"ir(
  %word = load volatile i32, ptr @table, align 4
  %again = icmp eq i32 %word, 0
  br i1 %again, label %head, label %done
done:
  ret i32 %a
)ir"
                                    : R"ir(
  ret i32 %a
)ir";
  return R"ir(
define i32 @f(i32 %a) personality ptr @__C_specific_handler {
entry:
  br label %head
head:
  invoke void @llvm.seh.try.begin() to label %body unwind label %dispatch
body:
  %cold = icmp eq i32 %a, 0
  br i1 %cold, label %raise, label %end
)ir" + (BehindTheEnd ? End + Raise : Raise + End) +
         R"ir(
dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
  store volatile i32 9, ptr @table, align 4
  br label %after
after:
)ir" + After +
         R"ir(}
)ir";
}

TEST(SEHTryBlocks, ABlockLaidOutBehindTheEndStaysInItsTry) {
  // The range guards the call wherever its block is laid out.  A `__try`
  // over the blocks between the markers alone would print it behind the
  // clause, where C raises its exception past this function's handler.  The
  // code behind the `__try` may run it again: that way into the range is no
  // way out of it.
  for (const bool InALoop : {false, true})
    for (const bool BehindTheEnd : {false, true}) {
      const std::string C = printed(coldCall(BehindTheEnd, InALoop));
      EXPECT_TRUE(standsInATry(C, "work(1)")) << C;
      EXPECT_FALSE(standsInATry(C, "return ")) << C;
      EXPECT_EQ(llvm::StringRef(C).count("work(1)"), 1u) << C;
      EXPECT_FALSE(llvm::StringRef(C).contains("not lowered")) << C;
    }
}

// --- The accesses lifted IR makes volatile ---

/// The accesses of `g` in \p Body that are volatile once \p Readers see what
/// its blocks named "in…" leave: a load by its name, a store by the number it
/// stores.
std::vector<std::string> volatileAccesses(llvm::StringRef Body,
                                          FrameReaders Readers) {
  llvm::LLVMContext Context;
  auto Module = parsed(Context, Body);
  if (!Module)
    return {};
  llvm::Function &G = *Module->getFunction("g");
  std::set<llvm::BasicBlock *> Protected;
  const llvm::AllocaInst *Frame = nullptr;
  for (llvm::BasicBlock &Block : G) {
    if (Block.getName().starts_with("in"))
      Protected.insert(&Block);
    for (const llvm::Instruction &I : Block)
      if (I.getName() == "frame")
        Frame = llvm::cast<llvm::AllocaInst>(&I);
  }
  med_llvm_eh::makeGuardedAccessesVolatile(Protected, Frame, Readers);
  EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  std::vector<std::string> Volatile;
  for (const llvm::BasicBlock &Block : G)
    for (const llvm::Instruction &I : Block) {
      if (!I.isVolatile())
        continue;
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I))
        Volatile.push_back(std::to_string(
            llvm::cast<llvm::ConstantInt>(Store->getValueOperand())
                ->getZExtValue()));
      else
        Volatile.push_back(I.getName().str());
    }
  return Volatile;
}

/// Guarded code that uses its frame, a register's home, memory of the caller
/// and a global. \p Handler is the code behind its `__except`.
std::string guardedAccesses(llvm::StringRef Handler) {
  return (R"ir(
define i32 @g(ptr %p) personality ptr @__C_specific_handler {
entry:
  %frame = alloca [32 x i8], align 16
  %home = alloca i32, align 4
  %first = getelementptr i8, ptr %frame, i64 8
  %second = getelementptr i8, ptr %frame, i64 16
  store i32 1, ptr %first, align 4
  br label %in
in:
  store i32 2, ptr %first, align 4
  store i32 3, ptr %second, align 4
  store i32 4, ptr %home, align 4
  %own = load i32, ptr %first, align 4
  %far = load i32, ptr %p, align 4
  store i32 5, ptr %p, align 4
  %mapped = load i32, ptr @table, align 4
  store i32 6, ptr @table, align 4
  %got = invoke i32 @work(i32 7) to label %out unwind label %dispatch
out:
  store i32 8, ptr %p, align 4
  ret i32 0
dispatch:
  %switch = catchswitch within none [label %catch] unwind to caller
catch:
  %caught = catchpad within %switch [ptr null]
  catchret from %caught to label %handler
handler:
)ir" + Handler +
          R"ir(
}
)ir")
      .str();
}

using Names = std::vector<std::string>;

TEST(SEHGuardedCalls, OnlyAssemblyThatCallsNeedsALandingPad) {
  // An instruction raises its fault as a load does: the region covers it. An
  // `invoke` of it has no form in C.
  llvm::LLVMContext Context;
  const auto Module = parsed(Context, R"(
declare void @plain()
declare void @quiet() nounwind
declare i32 @llvm.ctpop.i32(i32)
define void @f(i32 %0) {
  call void @plain()
  call void @quiet()
  %2 = call i32 @llvm.ctpop.i32(i32 %0)
  call void asm sideeffect "divl $0", "r,~{eax},~{edx}"(i32 %0)
  call void asm sideeffect unwind "blr x8", "~{x30}"()
  ret void
}
)");
  ASSERT_TRUE(Module);
  std::vector<bool> Unwinds;
  for (const llvm::Instruction &I : Module->getFunction("f")->front())
    if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&I))
      Unwinds.push_back(neverd::med_llvm_eh::callMayUnwind(*Call));
  EXPECT_EQ(Unwinds, (std::vector<bool>{true, false, false, false, true}));
}

TEST(SEHGuardedAccesses, AHandlerSeesTheBytesItsCodeReads) {
  EXPECT_EQ(volatileAccesses(guardedAccesses(R"ir(
  %seen = load i32, ptr %first, align 4
  ret i32 %seen
)ir"),
                             FrameReaders::Handlers),
            (Names{"2", "far", "5", "6"}));
  // One byte of the other slot is enough, and no reader leaves both plain.
  EXPECT_EQ(volatileAccesses(guardedAccesses(R"ir(
  %last = getelementptr i8, ptr %frame, i64 19
  %seen = load i8, ptr %last, align 1
  %wide = zext i8 %seen to i32
  ret i32 %wide
)ir"),
                             FrameReaders::Handlers),
            (Names{"3", "far", "5", "6"}));
  EXPECT_EQ(volatileAccesses(guardedAccesses("  ret i32 1\n"),
                             FrameReaders::Handlers),
            (Names{"far", "5", "6"}));
}

TEST(SEHGuardedAccesses, AnIndexedReadMaySeeTheWholeFrame) {
  EXPECT_EQ(volatileAccesses(guardedAccesses(R"ir(
  %index = load i64, ptr %p, align 8
  %at = getelementptr i8, ptr %frame, i64 %index
  %seen = load i32, ptr %at, align 4
  ret i32 %seen
)ir"),
                             FrameReaders::Handlers),
            (Names{"2", "3", "far", "5", "6"}));
}

TEST(SEHGuardedAccesses, ACallbackSeesAndChangesEveryByteOfTheFrame) {
  EXPECT_EQ(volatileAccesses(guardedAccesses("  ret i32 1\n"),
                             FrameReaders::Callbacks),
            (Names{"2", "3", "own", "far", "5", "6"}));
}

} // namespace
