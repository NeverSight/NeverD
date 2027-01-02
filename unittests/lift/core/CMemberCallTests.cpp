//===- CMemberCallTests.cpp - Calls through a member's function pointer ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check in both C views how many arguments a call keeps that goes through a
/// member of a record whose function type the debug information tells.
//===----------------------------------------------------------------------===//

#include "HighBodyBuilder.h"
#include "PointerCallText.h"
#include "gtest/gtest.h"

#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/NdTypes.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace neverd;
using high_body::Word;

/// f(table, a, b, c) { return table->entry(a, b, c); } of a program that tells
/// the type of `entry`.
struct Program : NullDebugContext {
  FunctionSym F;

  explicit Program(TypeRef Entry) {
    // Keep the typedef distinct so the receiver can be named "table" in C.
    const TypeRef Table = NdType::makeNamedRecord("dispatch_table", 8);
    Table->FieldDisplayNames = {"entry"};
    Table->FieldDisplayOffsets = {0};
    Table->FieldDisplayTypes = {NdType::makePtr(std::move(Entry))};
    F.Name = "f";
    F.Addr = 0x1000;
    F.ReturnType = Word;
    F.Params.emplace_back("table", NdType::makePtr(Table));
    for (const char *Name : {"a", "b", "c"})
      F.Params.emplace_back(Name, Word);
  }
  std::optional<FunctionSym> resolveFunction(va_t VA) const override {
    return VA == F.Addr ? std::optional(F) : std::nullopt;
  }
  bool hasInfo() const override { return true; }

  std::string highC() {
    high_body::Function Body;
    Body.Debug = this;
    Body.F.Params.clear();
    for (const auto &Param : F.Params)
      Body.F.Params.emplace_back(Param.first, Param.second);
    const ExprPtr Call = Body.called(
        "indirect", {Body.parameter(1), Body.parameter(2), Body.parameter(3)});
    Call->IsIndirectCall = true;
    Call->IndirectTarget =
        Body.load(Body.variable(MedVar::Param, 0, 0, F.Params[0].second));
    return Body.returns(Call).source();
  }

  /// \p Arguments are those of the call in LLVM IR.
  std::string llvmC(llvm::StringRef Arguments) {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    const auto Module = llvm::parseAssemblyString(
        ("define i64 @f(ptr %table, i64 %a, i64 %b, i64 %c) {\n"
         "  %entry = load ptr, ptr %table\n  %result = call i64 %entry(" +
         Arguments + ")\n  ret i64 %result\n}\n")
            .str(),
        Error, Context);
    if (!Module) {
      ADD_FAILURE() << Error.getMessage().str();
      return "";
    }
    rewrite_source::setOriginalVA(*Module->getFunction("f"), F.Addr);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, this));
    return Source;
  }
};

/// How many arguments the call through the member has in \p Source.
int argumentsOf(const std::string &Source) {
  EXPECT_NE(Source.find("(table->entry))("), std::string::npos) << Source;
  return pointer_call_text_test::pointerCallArguments(Source);
}

/// How many of three words the call passes where the member points to a
/// function that takes \p Params, the same in both views.
int passed(std::vector<TypeRef> Params, TypeRef Result = Word,
           bool Variadic = false) {
  Program P(NdType::makeFunc(std::move(Result), std::move(Params),
                             types::CallingConvention::Unspecified, Variadic));
  const int LLVM = argumentsOf(P.llvmC("i64 %a, i64 %b, i64 %c"));
  EXPECT_EQ(argumentsOf(P.highC()), LLVM);
  return LLVM;
}

/// The same for LLVM C and the \p Arguments.
int passed(std::vector<TypeRef> Params, const char *Arguments) {
  Program P(NdType::makeFunc(Word, std::move(Params)));
  return argumentsOf(P.llvmC(Arguments));
}

// The word a caller pushes to make room on the stack is no argument.
TEST(CMemberCall, PassesTheParametersOfTheMembersType) {
  EXPECT_EQ(passed({Word}), 1);
  EXPECT_EQ(passed({NdType::makePtr(Word), NdType::makeInt(1, false)}), 2);
  EXPECT_EQ(passed({Word, Word}, NdType::makeVoid()), 2);
  EXPECT_EQ(passed({Word}, NdType::makeFloat(8)), 1);
}

TEST(CMemberCall, KeepsWhatTheMembersTypeDoesNotCount) {
  const TypeRef Pair = NdType::makeNamedRecord("pair", 16);
  // As many as a caller likes behind the parameters.
  EXPECT_EQ(passed({Word}, Word, /*Variadic=*/true), 3);
  // The address of the result first.
  EXPECT_EQ(passed({Word, Word}, Pair), 3);
  EXPECT_EQ(passed({Word, Word}, TypeRef()), 3);
  // The two words of one record, or of one number.
  EXPECT_EQ(passed({Pair, Word}), 3);
  EXPECT_EQ(passed({NdType::makeInt(16, false), Word}), 3);
  // Two short numbers travel in a register each on AArch64.
  EXPECT_EQ(passed({NdType::makeNamedRecord("shorts", 8), Word}), 3);
  EXPECT_EQ(passed({nullptr, Word}), 3);
  EXPECT_EQ(passed({NdType::makeInt(0, false), Word}), 3);
  EXPECT_EQ(passed({}), 3);
}

// A register the caller left set for something else travels with the arguments
// where it may be one.
TEST(CMemberCall, KeepsWhatStandsAtAnotherKindOfParameter) {
  const TypeRef Number = NdType::makeFloat(8);
  EXPECT_EQ(passed({Word, Word}, "i64 %a, i64 %b, <2 x i64> zeroinitializer"),
            2);
  EXPECT_EQ(passed({Word, Word}, "i64 %a, <2 x i64> zeroinitializer, i64 %b"),
            3);
  EXPECT_EQ(passed({Number}, "i64 %a, double 1.0"), 2);
  EXPECT_EQ(passed({Word, Number}, "i64 %a, i64 %b, double 1.0"), 3);
  EXPECT_EQ(passed({Word, Number}, "i64 %a, double 1.0, i64 %b"), 2);
  EXPECT_EQ(passed({Word, Number}, "i64 %a, <2 x i64> zeroinitializer, i64 %b"),
            2);
  // Most ABIs count the two kinds each by itself, and those calls list the
  // floating registers behind the others.
  EXPECT_EQ(
      passed({Number, Word}, "i64 %a, double 1.0, <2 x i64> zeroinitializer"),
      2);
  EXPECT_EQ(passed({Word, Number, Word},
                   "i64 %a, i64 %b, double 1.0, <2 x i64> zeroinitializer"),
            3);
}

} // namespace
