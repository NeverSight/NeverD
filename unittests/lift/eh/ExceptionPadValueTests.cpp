//===- ExceptionPadValueTests.cpp - Pad PHIs as LLVM C slots -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A PHI of an exception pad takes the value of the edge the unwind came
/// along. LLVM C gives it a slot, as WinEH preparation does: each edge stores
/// its value before the invoke that raises, the cleanup that ends or, for a
/// dispatch that declines, on each edge into that dispatch, and the clause
/// reads the slot (slotExceptionPadValues). Before, the clause read a
/// variable no statement assigned.
///
//===----------------------------------------------------------------------===//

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
#include <vector>

namespace {

using namespace neverd;

constexpr const char *Prelude = R"ir(
target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-windows-msvc"
declare void @work(i32)
declare i32 @__C_specific_handler(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
)ir";

struct Printed {
  std::string Source;
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
};

/// The LLVM C of \p Body as a whole unit that names what it leaves out.
Printed print(const char *Body) {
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
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.RefusedDefinitions = &Result.Refused;
  EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  OS.flush();
  return Result;
}

/// The text of \p Name's definition in \p Source, or nothing.
std::string definition(llvm::StringRef Source, llvm::StringRef Name) {
  const size_t At = Source.find(("\nuint32_t " + Name + "(").str());
  if (At == llvm::StringRef::npos)
    return {};
  const size_t End = Source.find("\n}\n", At);
  return Source.slice(At + 1, End == llvm::StringRef::npos ? End : End + 3)
      .str();
}

/// The position of the last statement before \p Call in \p Text that stores
/// \p Value, or npos.
size_t storeBefore(llvm::StringRef Text, llvm::StringRef Call,
                   llvm::StringRef Value) {
  const size_t CallAt = Text.find(Call);
  if (CallAt == llvm::StringRef::npos)
    return llvm::StringRef::npos;
  return Text.take_front(CallAt).rfind((" = " + Value + ";").str());
}

TEST(ExceptionPadValue, CleanupReadsTheValueEachInvokeStored) {
  const Printed Unit = print(R"ir(
define i32 @f(i32 %a) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %mid unwind label %pad
mid:
  invoke void @work(i32 2) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 0
pad:
  %v = phi i32 [ 5, %entry ], [ 6, %body ], [ 7, %mid ], [ 8, %end ]
  %c = cleanuppad within none []
  call void @work(i32 %v) [ "funclet"(token %c) ]
  cleanupret from %c unwind to caller
}
)ir");
  EXPECT_TRUE(Unit.Refused.empty())
      << Unit.Refused.front().Name << ": " << Unit.Refused.front().Reason;
  const std::string Function = definition(Unit.Source, "f");
  ASSERT_FALSE(Function.empty()) << Unit.Source;
  // Each call that can raise is preceded by the value its edge carries.
  const size_t SixAt = storeBefore(Function, "work(1);", "6");
  const size_t SevenAt = storeBefore(Function, "work(2);", "7");
  ASSERT_NE(SixAt, std::string::npos) << Function;
  ASSERT_NE(SevenAt, std::string::npos) << Function;
  EXPECT_LT(SixAt, Function.find("work(1);")) << Function;
  EXPECT_LT(Function.find("work(1);"), SevenAt) << Function;
  // The finally reads the slot those stores wrote.
  const size_t Finally = Function.find("__finally");
  ASSERT_NE(Finally, std::string::npos) << Function;
  EXPECT_NE(Function.find("volatile", Finally), std::string::npos) << Function;
}

TEST(ExceptionPadValue, DeclinedDispatchCarriesItsValue) {
  // An inner __except declines into an outer __finally, whose value is the
  // one the dispatch received.
  const Printed Unit = print(R"ir(
define i32 @g(i32 %a) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %outer unwind label %finally.pad
outer:
  invoke void @llvm.seh.try.begin() to label %inner unwind label %except.dispatch
inner:
  invoke void @work(i32 1) to label %inner.next unwind label %except.dispatch
inner.next:
  invoke void @work(i32 2) to label %inner.end unwind label %except.dispatch
inner.end:
  invoke void @llvm.seh.try.end() to label %outer.end unwind label %except.dispatch
handler:
  invoke void @llvm.seh.try.begin() to label %outer.end unwind label %finally.pad
outer.end:
  invoke void @llvm.seh.try.end() to label %done unwind label %finally.pad
done:
  ret i32 0
except.dispatch:
  %which = phi i32 [ 10, %outer ], [ 11, %inner ], [ 12, %inner.next ], [ 13, %inner.end ]
  %switch = catchswitch within none [label %except.pad] unwind label %finally.pad
except.pad:
  %catch = catchpad within %switch [ptr null]
  catchret from %catch to label %handler
finally.pad:
  %v = phi i32 [ 0, %entry ], [ %which, %except.dispatch ], [ 2, %handler ], [ 3, %outer.end ]
  %cleanup = cleanuppad within none []
  call void @work(i32 %v) [ "funclet"(token %cleanup) ]
  cleanupret from %cleanup unwind to caller
}
)ir");
  EXPECT_TRUE(Unit.Refused.empty())
      << Unit.Refused.front().Name << ": " << Unit.Refused.front().Reason;
  const std::string Function = definition(Unit.Source, "g");
  ASSERT_FALSE(Function.empty()) << Unit.Source;
  EXPECT_EQ(Function.find("not lowered"), std::string::npos) << Function;
  EXPECT_NE(storeBefore(Function, "work(1);", "0xB"), std::string::npos)
      << Function;
  EXPECT_NE(storeBefore(Function, "work(2);", "0xC"), std::string::npos)
      << Function;
}

TEST(ExceptionPadValue, FrozenUndefinedEdgePrints) {
  // The begin marker's edge has no value: the slot holds one anyway, so the
  // frozen read is defined and the function prints.
  const Printed Unit = print(R"ir(
define i32 @h(i32 %a) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 0
pad:
  %normal = phi i1 [ undef, %entry ], [ false, %body ], [ true, %end ]
  %c = cleanuppad within none []
  %frozen = freeze i1 %normal
  %count = select i1 %frozen, i32 100, i32 99
  call void @work(i32 %count) [ "funclet"(token %c) ]
  cleanupret from %c unwind to caller
}
)ir");
  EXPECT_TRUE(Unit.Refused.empty())
      << Unit.Refused.front().Name << ": " << Unit.Refused.front().Reason;
  const std::string Function = definition(Unit.Source, "h");
  ASSERT_FALSE(Function.empty()) << Unit.Source;
  EXPECT_NE(storeBefore(Function, "work(1);", "0"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("? 100 : 99"), std::string::npos) << Function;
}

TEST(ExceptionPadValue, AggregatePadValueRefusesTheFunction) {
  // A slot holds a scalar: a pad value of another type would print as a
  // variable nothing assigns, so the function is left out, with why.
  const Printed Unit = print(R"ir(
define i32 @k(i32 %a) personality ptr @__C_specific_handler {
entry:
  invoke void @llvm.seh.try.begin() to label %body unwind label %pad
body:
  invoke void @work(i32 1) to label %end unwind label %pad
end:
  invoke void @llvm.seh.try.end() to label %done unwind label %pad
done:
  ret i32 0
pad:
  %pair = phi { i32, i32 } [ zeroinitializer, %entry ], [ { i32 1, i32 2 }, %body ], [ { i32 3, i32 4 }, %end ]
  %c = cleanuppad within none []
  %first = extractvalue { i32, i32 } %pair, 0
  call void @work(i32 %first) [ "funclet"(token %c) ]
  cleanupret from %c unwind to caller
}
)ir");
  ASSERT_EQ(Unit.Refused.size(), 1u) << Unit.Source;
  EXPECT_NE(Unit.Refused.front().Reason.find(
                "exception pad value has no C form: an exception pad value "
                "has no scalar C type"),
            std::string::npos)
      << Unit.Refused.front().Reason;
}

} // namespace
