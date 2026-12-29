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
/// and what LLVM C prints for them.
///
//===----------------------------------------------------------------------===//

#include "COFFSEHFaults.h"
#include "COFFSEHStates.h"
#include "MedLLVMEHHelpers.h"
#include "MedLLVMGuardedAccesses.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>
#include <set>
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
declare i32 @work(i32)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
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
std::string printed(llvm::StringRef Body, Arch TheArch = Arch::X64) {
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
  Options.PreserveLLVMFunctionTypes = true;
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

TEST(SEHFaultCare, AValueReadBehindAPlainFaultStaysInMemory) {
  const std::string C = printed(oneTry("", Faults, "  ret i32 %a"));
  EXPECT_TRUE(llvm::StringRef(C).contains("__attribute__((optnone))")) << C;
  EXPECT_FALSE(llvm::StringRef(C).contains("noinline")) << C;
}

TEST(SEHFaultCare, AFaultThatKeepsNothingIsNotExpandedInACaller) {
  const std::string C = printed(oneTry("", Faults, "  ret i32 4"));
  EXPECT_TRUE(llvm::StringRef(C).contains("__declspec(noinline)")) << C;
  EXPECT_FALSE(llvm::StringRef(C).contains("optnone")) << C;
}

TEST(SEHFaultCare, ACallInTheTryKeepsTheValuesItself) {
  const std::string C = printed(oneTry("",
                                       R"ir(
  %got = invoke i32 @work(i32 1) to label %end unwind label %dispatch
)ir",
                                       "  ret i32 %a"));
  EXPECT_FALSE(llvm::StringRef(C).contains("optnone")) << C;
  EXPECT_FALSE(llvm::StringRef(C).contains("noinline")) << C;
}

TEST(SEHFaultCare, AnAddressNeededOnBothSidesIsSuchAValue) {
  const std::string Address = R"ir(
  %index = and i32 %a, 3
  %at = getelementptr [4 x i32], ptr @table, i32 0, i32 %index
  store i32 1, ptr %at, align 4
)ir";
  const std::string C = printed(oneTry(Address, Faults, "  ret i32 4"));
  EXPECT_TRUE(llvm::StringRef(C).contains("__attribute__((optnone))")) << C;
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
