//===- CSymbolNameTests.cpp - The C names emitted for symbols -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/c/VariadicImportStub.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/LLVMSourceTypeHints.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/Twine.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <initializer_list>
#include <tuple>
#include <utility>

#ifndef NEVERD_RUNTIME_FIXTURE_COMPILER
#define NEVERD_RUNTIME_FIXTURE_COMPILER ""
#endif
#ifndef NEVERD_TEST_CLANG
#define NEVERD_TEST_CLANG ""
#endif

using namespace neverd;

namespace {

constexpr auto NotFound = std::string::npos;

HighStmt callStatement(const std::string &Target, va_t Address,
                       std::vector<ExprPtr> Arguments = {}) {
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall(Target, Address, std::move(Arguments));
  return Call;
}

HighStmt returnZero() {
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeConst(0, 8);
  return Return;
}

HighFunc function(const char *Name, va_t Entry, std::vector<HighStmt> Body) {
  HighFunc F;
  F.Name = Name;
  F.Entry = Entry;
  F.ReturnType = NdType::makeInt(8, false);
  F.Body = std::move(Body);
  F.Body.push_back(returnZero());
  return F;
}

std::string emitHighC(const std::vector<HighFunc> &Funcs, BinaryFormat Format,
                      Arch Target) {
  CEmitterOptions Options;
  Options.TheArch = Target;
  Options.Format = Format;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  EXPECT_TRUE(HighCEmitter().emit(Funcs, OS, Options));
  return Text;
}

/// Foo::run() calls two constructors of Bar, operator delete and a C
/// function whose own name starts with underscores.
std::vector<HighFunc> cxxCaller(const char *Prefix) {
  const std::string P = Prefix;
  return {function(
      (P + "_ZN3Foo3runEv").c_str(), 0x1000,
      {callStatement(P + "_ZN3BarC1Ev", 0x2000),
       callStatement(P + "_ZN3BarC2Ei", 0x2010, {HighExpr::makeConst(7, 4)}),
       callStatement(P + "_ZdlPv", 0x2020, {HighExpr::makeConst(0, 8)}),
       callStatement(P + "__nd_probe_hook", 0x2030)})};
}

TEST(CSymbolNames, SignalSetCallsKeepTheirFunctionIdentity) {
  MedVar Set;
  Set.Kind = MedVar::Param;
  Set.TheArch = Arch::X64;
  Set.Id = 0;
  Set.Size = 8;
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  auto Caller = function("add_signal", 0x1000,
                         {callStatement("sigaddset", 0x2000,
                                        {HighExpr::makeVar(Set, Pointer),
                                         HighExpr::makeConst(2, 4)})});
  Caller.Params = {{"arg0", Pointer}};
  const auto Source = emitHighC({Caller}, BinaryFormat::ELF, Arch::X64);
  const auto Header = Source.find("#include <signal.h>");
  const auto Undef = Source.find("#undef sigaddset\n");
  const auto Call = Source.find("sigaddset(");
  ASSERT_NE(Call, NotFound) << Source;
  EXPECT_LT(Header, Undef) << Source;
  EXPECT_LT(Undef, Call) << Source;
  source_call_execution_test::checkSyntax(Source, {"-std=gnu11"});
}

TEST(CSymbolNames, EveryMsvcInstanceKeepsItsOwnName) {
  // Math::Clamp<float> and Math::Clamp<double> share the stem `Clamp`, as
  // every instance of one template does.  One declaration types all calls to
  // a name, and its label links them to one function: each instance has a name
  // of its own and links by its symbol, whether or not the results of its
  // calls differ.
  const std::string Single = "??$Clamp@M@Math@@YAMM@Z";
  const std::string Double = "??$Clamp@N@Math@@YANN@Z";
  for (const uint16_t SecondWidth : {8, 4}) {
    SCOPED_TRACE(SecondWidth);
    HighStmt First = callStatement(Single, 0x2000);
    First.CallExpr->Type = NdType::makeFloat(4);
    HighStmt Second = callStatement(Double, 0x2010);
    Second.CallExpr->Type = NdType::makeFloat(SecondWidth);
    std::string Text;
    try {
      Text = emitHighC(
          {function("run_math", 0x1000, {std::move(First), std::move(Second)})},
          BinaryFormat::COFF, Arch::X64);
    } catch (const std::exception &Error) {
      ADD_FAILURE() << Error.what();
    }
    EXPECT_NE(Text.find("Clamp("), NotFound) << Text;
    EXPECT_NE(Text.find("Clamp_2("), NotFound) << Text;
    EXPECT_NE(Text.find(Single), NotFound) << Text;
    EXPECT_NE(Text.find(Double), NotFound) << Text;
  }
}

TEST(CSymbolNames, MadeUpNamesPassOverTheProgramsNames) {
  // The text numbers the values it keeps in variables: t5_1, v7, v9_1.  A
  // program's parameters may have these names, and so may the functions of the
  // same unit, which a variable of that name would hide.
  const TypeRef Word = NdType::makeInt(8, true);
  const auto Binary = [&](NdOp Op, ExprPtr Left, ExprPtr Right) {
    auto Result = HighExpr::makeBinop(Op, std::move(Left), std::move(Right));
    Result->Type = Word;
    return Result;
  };
  const auto Number = [&](uint64_t Value) {
    auto Result = HighExpr::makeConst(Value, 8);
    Result->Type = Word;
    return Result;
  };
  std::vector<MedVar> Values(4);
  Values[0].Kind = Values[1].Kind = Values[3].Kind = MedVar::Temp;
  Values[2].Kind = MedVar::Reg;
  Values[0].Id = 5;
  Values[1].Id = 40;
  Values[1].RenameTag = 7;
  Values[2].Id = 9;
  Values[3].Id = 6;
  for (MedVar &Value : Values) {
    Value.Size = 8;
    Value.SSAVer = 1;
  }
  const auto Parameter = [&](int Index) {
    MedVar Value;
    Value.Kind = MedVar::Param;
    Value.Id = Index;
    Value.Size = 8;
    return HighExpr::makeVar(Value, Word);
  };
  HighFunc Meets;
  Meets.Name = "meets";
  Meets.Entry = 0x1000;
  Meets.ReturnType = Word;
  Meets.Params = {{"t5_1", Word}, {"v7", Word}, {"v9_1", Word}, {"N", Word}};
  ExprPtr Sum = Number(0);
  for (int I = 0; I < 4; ++I) {
    // Each value is read twice, so it is kept.
    HighStmt Keep;
    Keep.Kind = StmtKind::Assign;
    Keep.Dst = HighExpr::makeVar(Values[I], Word);
    Keep.Val = HighExpr::makeCall("t6_1", 0x2000, {Parameter(I)});
    Keep.Val->Type = Word;
    Meets.Body.push_back(std::move(Keep));
    const auto Read = [&] { return HighExpr::makeVar(Values[I], Word); };
    Sum = Binary(NdOp::INT_ADD, std::move(Sum),
                 Binary(NdOp::INT_ADD, Parameter(I),
                        Binary(NdOp::INT_MULT, Read(), Read())));
  }
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = std::move(Sum);
  Meets.Body.push_back(std::move(Return));

  HighFunc Called;
  Called.Name = "t6_1";
  Called.Entry = 0x2000;
  Called.ReturnType = Word;
  Called.Params = {{"X", Word}};
  HighStmt Triple;
  Triple.Kind = StmtKind::Return;
  Triple.RetVal = Binary(NdOp::INT_MULT, Parameter(0), Number(3));
  Called.Body.push_back(std::move(Triple));

  const std::string Source =
      emitHighC({Called, Meets}, BinaryFormat::ELF, Arch::X64);
  source_call_execution_test::compileAndRun(
      Source + "\nint main(void) {\n"
               "  return meets(2, 3, 4, 5) != 2 + 36 + 3 + 81 + 4 + 144 + 5 + "
               "225;\n}\n");
}

TEST(CSymbolNames, FunctionsStepAroundTheStorageTheTextNames) {
  // A definition may declare storage of these names, which would hide a
  // function its body calls.
  for (const std::string Name :
       {"stack_storage", "frame_base", "seh_exception_code"}) {
    const std::string Source =
        emitHighC({function(Name.c_str(), 0x2000, {}),
                   function("caller", 0x1000, {callStatement(Name, 0x2000)})},
                  BinaryFormat::ELF, Arch::X64);
    EXPECT_EQ(Source.find(" " + Name + "("), NotFound) << Source;
    EXPECT_NE(Source.find("/* " + Name + " */"), NotFound) << Source;
  }
}

TEST(CSymbolNames, NumberedMembersKeepTheRulesOfTheirKind) {
  // Two constructors of one class share the stem `Item_ctor`.  The second is
  // numbered and still a constructor: it takes its object first, and links by
  // its own symbol.
  const std::string First = "??0Item@@QEAA@H@Z", Second = "??0Item@@QEAA@HH@Z";
  const auto Argument = [](uint64_t Value) {
    return HighExpr::makeConst(Value, 8);
  };
  const std::string Source = emitHighC(
      {function("run", 0x1000,
                {callStatement(First, 0x2000, {Argument(64), Argument(1)}),
                 callStatement(Second, 0x2010,
                               {Argument(96), Argument(2), Argument(3)})})},
      BinaryFormat::COFF, Arch::X64);
  for (const auto &[Name, Symbol] :
       {std::pair("Item_ctor", First), std::pair("Item_ctor_2", Second)}) {
    EXPECT_NE(Source.find(std::string(Name) + "(Item* this, ...)"), NotFound)
        << Source;
    EXPECT_NE(Source.find("__asm__(\"" + Symbol + "\")"), NotFound) << Source;
  }
}

TEST(CSymbolNames, AMethodThatReadsLikeAMemberKeepsItsArguments) {
  // Text::assign(const unsigned char *, int) and operator= both read
  // Text_assign. Only the operator takes one argument besides its object.
  const std::string Operator = "??4Text@@QEAAAEAV0@AEBV0@@Z";
  const std::string Method = "?assign@Text@@QEAAXPEBEH@Z";
  const auto Arguments = [] {
    return std::vector{HighExpr::makeConst(64, 8), HighExpr::makeConst(96, 8),
                       HighExpr::makeConst(7, 8)};
  };
  const auto Check = [](const std::string &Source) {
    llvm::SmallVector<llvm::StringRef, 2> Passed;
    llvm::StringRef Rest = Source;
    for (size_t At; (At = Rest.find("  Text_assign")) != NotFound;) {
      Rest = Rest.drop_front(At + 2);
      Passed.push_back(Rest.take_until([](char C) { return C == '\n'; }));
    }
    ASSERT_EQ(Passed.size(), 2u) << Source;
    EXPECT_EQ(Passed[0].count(", "), 1u) << Source;
    EXPECT_EQ(Passed[1].count(", "), 2u) << Source;
    EXPECT_TRUE(Passed[1].ends_with("7);")) << Source;
  };
  Check(emitHighC({function("run", 0x1000,
                            {callStatement(Operator, 0x2000, Arguments()),
                             callStatement(Method, 0x2010, Arguments())})},
                  BinaryFormat::COFF, Arch::X64));

  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare i64 @"??4Text@@QEAAAEAV0@AEBV0@@Z"(i64, i64, i64)
declare i64 @"?assign@Text@@QEAAXPEBEH@Z"(i64, i64, i64)
define void @run() {
  call i64 @"??4Text@@QEAAAEAV0@AEBV0@@Z"(i64 64, i64 96, i64 7)
  call i64 @"?assign@Text@@QEAAXPEBEH@Z"(i64 64, i64 96, i64 7)
  ret void
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  Check(Source);
}

TEST(CSymbolNames, ABIUnderscoreOnlyWhereTheFormatAddsOne) {
  EXPECT_TRUE(hasABIUnderscore(BinaryFormat::MachO, Arch::AArch64));
  EXPECT_TRUE(hasABIUnderscore(BinaryFormat::COFF, Arch::X86));
  EXPECT_FALSE(hasABIUnderscore(BinaryFormat::COFF, Arch::X64));
  EXPECT_FALSE(hasABIUnderscore(BinaryFormat::ELF, Arch::X64));
  EXPECT_EQ(cNameOfSymbol("_printf", BinaryFormat::MachO, Arch::X64), "printf");
  EXPECT_EQ(cNameOfSymbol("__libc_start_main", BinaryFormat::ELF, Arch::X64),
            "__libc_start_main");
  EXPECT_EQ(symbolOfCName("_ZdlPv", BinaryFormat::MachO, Arch::AArch64),
            "__ZdlPv");
  EXPECT_EQ(symbolOfCName("_ZdlPv", BinaryFormat::ELF, Arch::X64), "_ZdlPv");
}

TEST(CSymbolNames, StdcallNamesSpellTheBytesTheirRoutinesPop) {
  // An import library's thunk and its slot, as MinGW links
  // NlsValidateLocale(lcid, flags).
  const auto Bytes = [](llvm::StringRef Symbol) {
    return stdcallArgumentBytes(Symbol, BinaryFormat::COFF, Arch::X86);
  };
  EXPECT_EQ(Bytes("_NlsValidateLocale@8"), 8u);
  EXPECT_EQ(Bytes("__imp__NlsValidateLocale@8"), 8u);
  EXPECT_EQ(Bytes("_GetLastError@0"), 0u);
  // cdecl and fastcall names, a C++ one, a GCC clone and stray `@`s.
  EXPECT_EQ(Bytes("_printf"), std::nullopt);
  EXPECT_EQ(Bytes("@InterlockedIncrement@4"), std::nullopt);
  EXPECT_EQ(Bytes("?f@@YGXH@Z"), std::nullopt);
  EXPECT_EQ(Bytes("_RtlNtStatusToDosErrorNoTeb@4.part.0"), std::nullopt);
  EXPECT_EQ(Bytes("_Name@"), std::nullopt);
  EXPECT_EQ(Bytes("_@8"), std::nullopt);
  // Only 32-bit Windows decorates stdcall names.
  EXPECT_EQ(stdcallArgumentBytes("_Sleep@4", BinaryFormat::COFF, Arch::X64),
            std::nullopt);
  EXPECT_EQ(stdcallArgumentBytes("_Sleep@4", BinaryFormat::ELF, Arch::X86),
            std::nullopt);
}

TEST(CSymbolNames, ElfCxxCallsReadByScopeAndLinkByMangledName) {
  const std::string Source =
      emitHighC(cxxCaller(""), BinaryFormat::ELF, Arch::X64);
  // The definition reads by its scopes and names its signature above.
  EXPECT_NE(Source.find("/* Foo::run() */\n"), NotFound) << Source;
  EXPECT_NE(Source.find(" Foo_run("), NotFound) << Source;
  // Both constructors stay distinct, each linking by its own symbol.
  EXPECT_NE(
      Source.find("Bar_ctor() __asm__(\"_ZN3BarC1Ev\"); /* Bar::Bar() */"),
      NotFound)
      << Source;
  EXPECT_NE(
      Source.find("Bar_ctor_2() __asm__(\"_ZN3BarC2Ei\"); /* Bar::Bar(int) */"),
      NotFound)
      << Source;
  EXPECT_NE(Source.find("operator_delete() __asm__(\"_ZdlPv\"); /* operator "
                        "delete(void*) */"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("Bar_ctor();"), NotFound) << Source;
  EXPECT_NE(Source.find("Bar_ctor_2(7);"), NotFound) << Source;
  EXPECT_NE(Source.find("operator_delete((uint64_t)0);"), NotFound) << Source;
  // An ELF symbol's underscores are part of its name.
  EXPECT_NE(Source.find("extern int __nd_probe_hook();"), NotFound) << Source;
  EXPECT_NE(Source.find("__nd_probe_hook();"), NotFound) << Source;
  // MSVC's member rules do not describe Itanium constructors.
  EXPECT_EQ(Source.find("__fastcall"), NotFound) << Source;
}

TEST(CSymbolNames, RenamedNoreturnImportsStillNeverReturn) {
  // std::__throw_bad_alloc() reads by its scopes, but its call still ends the
  // path; the declaration must say so, or C falls through.
  const std::string Source =
      emitHighC({function("_ZN3Foo3runEv", 0x1000,
                          {callStatement("_ZSt17__throw_bad_allocv", 0x2000)})},
                BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(Source.find(" std___throw_bad_alloc() "
                        "__asm__(\"_ZSt17__throw_bad_allocv\") "
                        "__attribute__((noreturn));"),
            NotFound)
      << Source;
}

TEST(CSymbolNames, KnownAritiesFollowTheSymbol) {
  // The runtime tables know `_Unwind_Resume` and `_ZSt9terminatev` by their
  // symbols, which their C names keep or read by scope; declarations and
  // calls take the tables' prototype or arity either way.
  const std::string Source =
      emitHighC({function("resume", 0x1000,
                          {callStatement("_Unwind_Resume", 0x2000,
                                         {HighExpr::makeConst(1, 8),
                                          HighExpr::makeConst(2, 8)})}),
                 function("terminate", 0x1100,
                          {callStatement("_ZSt9terminatev", 0x2010,
                                         {HighExpr::makeConst(3, 8)})})},
                BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(Source.find("extern void _Unwind_Resume(void *)"), NotFound)
      << Source;
  EXPECT_NE(Source.find("_Unwind_Resume((void *)1);"), NotFound) << Source;
  EXPECT_NE(Source.find(
                "extern int std_terminate(void) __asm__(\"_ZSt9terminatev\")"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("std_terminate();"), NotFound) << Source;
}

TEST(CSymbolNames, KnownArgumentsFillOneRegisterEach) {
  // MSVC's ARM compiler calls __intrinsic_setjmpex with the buffer and the
  // frame, and longjmp takes the buffer and the value everywhere: the
  // registers after them are not arguments, and on a 32-bit target each
  // argument is one 32-bit register.
  const std::string Source = emitHighC(
      {function(
          "jumps", 0x1000,
          {callStatement("__intrinsic_setjmpex", 0x2000,
                         {HighExpr::makeConst(1, 4), HighExpr::makeConst(2, 4),
                          HighExpr::makeConst(3, 4)}),
           callStatement("longjmp", 0x2010,
                         {HighExpr::makeConst(1, 4), HighExpr::makeConst(4, 4),
                          HighExpr::makeConst(5, 4),
                          HighExpr::makeConst(6, 4)})})},
      BinaryFormat::COFF, Arch::ARM);
  EXPECT_NE(Source.find("extern __attribute__((returns_twice)) int "
                        "__intrinsic_setjmpex(int32_t, int32_t);"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("__intrinsic_setjmpex(1, 2);"), NotFound) << Source;
  EXPECT_NE(Source.find("longjmp((void *)(uintptr_t)1, 4);"), NotFound)
      << Source;
}

TEST(CSymbolNames, LibraryPointerParametersTakeConvertedIntegers) {
  // C converts an integer to none of fputs's pointer parameters, nor a
  // pointer to an integer parameter: those values pass through casts, and
  // the integer argument of strncmp as it is.
  auto Param = [](int Id) {
    MedVar Var;
    Var.Kind = MedVar::Param;
    Var.Id = Id;
    Var.Size = 8;
    return HighExpr::makeVar(Var, NdType::makeInt(8));
  };
  HighFunc Report = function(
      "report", 0x1000,
      {callStatement("fputs", 0x2000, {Param(0), Param(1)}),
       callStatement("strncmp", 0x2010, {Param(0), Param(1), Param(2)}),
       callStatement("sink", 0x3000, {Param(3)})});
  Report.Params = {{"arg0", NdType::makeInt(8)},
                   {"arg1", NdType::makeInt(8)},
                   {"arg2", NdType::makeInt(8)},
                   {"arg3", NdType::makePtr()}};
  HighFunc Sink = function("sink", 0x3000, {});
  Sink.Params = {{"arg0", NdType::makeInt(8)}};
  const std::string Source =
      emitHighC({Report, Sink}, BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(Source.find("fputs((void *)(uintptr_t)arg0, "
                        "(void *)(uintptr_t)arg1);"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("strncmp((void *)(uintptr_t)arg0, "
                        "(void *)(uintptr_t)arg1, arg2);"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("sink((uintptr_t)arg3);"), NotFound) << Source;
}

TEST(CSymbolNames, TheEntryStackPointerIsAValue) {
  // `_start` passes the stack pointer it was entered with to
  // __libc_start_main as stack_end.  No statement assigns frame_base, and it
  // is a known value all the same.
  MedVar EntrySP;
  EntrySP.Kind = MedVar::Reg;
  EntrySP.TheArch = Arch::X64;
  EntrySP.Size = 8;
  EntrySP.RegOff = getTargetRegInfo(Arch::X64).StackPointer;
  // The value reaches the call through a copy, as `push rsp` leaves it.
  MedVar StackEnd;
  StackEnd.Kind = MedVar::Temp;
  StackEnd.TheArch = Arch::X64;
  StackEnd.Id = 7;
  StackEnd.SSAVer = 1;
  StackEnd.Size = 8;
  StackEnd.RenameTag = 0;
  const TypeRef U64 = NdType::makeInt(8, false);
  HighStmt Copy;
  Copy.Kind = StmtKind::Assign;
  Copy.Dst = HighExpr::makeVar(StackEnd, U64);
  Copy.Val = HighExpr::makeVar(EntrySP, U64);
  std::vector<ExprPtr> Args;
  for (uint64_t I = 0; I < 6; ++I)
    Args.push_back(HighExpr::makeConst(I, 8));
  Args.push_back(HighExpr::makeVar(StackEnd, U64));
  HighFunc Start =
      function("_start", 0x1000,
               {Copy, callStatement("__libc_start_main", 0x2000, Args)});
  Start.FrameSize = 16;
  const std::string Source = emitHighC({Start}, BinaryFormat::ELF, Arch::X64);
  // Its prototype's pointer parameters take the values through casts.
  EXPECT_NE(
      Source.find("__libc_start_main(0, 1, (char **)2, (void (*)(void))3, "
                  "(void (*)(void))4, (void (*)(void))5, (void *)"),
      NotFound)
      << Source;
  EXPECT_EQ(Source.find("unknown"), NotFound) << Source;
}

TEST(CSymbolNames, UndeterminedKnownArgumentsAreUnknown) {
  // A catch fragment whose incoming exception object the lift does not
  // track still passes it: the call takes the declared argument, unknown.
  const std::string Source =
      emitHighC({function("catch_fragment", 0x1000,
                          {callStatement("__cxa_begin_catch", 0x2000)})},
                BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(Source.find("extern void *__cxa_begin_catch(void *);"), NotFound)
      << Source;
  EXPECT_NE(
      Source.find("__cxa_begin_catch((void *)(uintptr_t)(__builtin_trap(), "
                  "0 /* no recovered semantics at 0x0 */));"),
      NotFound)
      << Source;
}

TEST(CSymbolNames, MachOLabelsCarryTheDecoration) {
  const std::string Source =
      emitHighC(cxxCaller("_"), BinaryFormat::MachO, Arch::AArch64);
  EXPECT_NE(Source.find(" Foo_run("), NotFound) << Source;
  EXPECT_NE(Source.find("Bar_ctor() __asm__(\"__ZN3BarC1Ev\");"), NotFound)
      << Source;
  // The C name of `___nd_probe_hook` is `__nd_probe_hook`; the compiler adds
  // the decoration back, so it needs no label.
  EXPECT_NE(Source.find("extern int __nd_probe_hook();"), NotFound) << Source;
}

/// The line after the first line of \p Source that is \p Line.
std::string lineAfter(llvm::StringRef Source, llvm::StringRef Line) {
  const size_t At = Source.find((Line + "\n").str());
  if (At == llvm::StringRef::npos)
    return {};
  return Source.substr(At + Line.size() + 1).split('\n').first.str();
}

TEST(CSymbolNames, DefinitionsStepAsideFromTheCRuntime) {
  const std::string Source = emitHighC(
      {function("_start", 0x1000, {callStatement("_helper", 0x1100)}),
       function("_helper", 0x1100, {}), function("_init", 0x1200, {})},
      BinaryFormat::ELF, Arch::X64);
  // glibc's start files define _start and _init themselves.
  EXPECT_NE(Source.find(" start("), NotFound) << Source;
  EXPECT_NE(Source.find(" init("), NotFound) << Source;
  EXPECT_EQ(Source.find(" _start("), NotFound) << Source;
  // Each names its symbol above its definition, as the listing names it.
  EXPECT_NE(lineAfter(Source, "/* _start */").find(" start("), NotFound)
      << Source;
  EXPECT_NE(lineAfter(Source, "/* _init */").find(" init("), NotFound)
      << Source;
  // Other definitions keep their names, which need no comment.
  EXPECT_NE(Source.find(" _helper("), NotFound) << Source;
  EXPECT_NE(Source.find("_helper();"), NotFound) << Source;
  EXPECT_EQ(Source.find("/* _helper */"), NotFound) << Source;
}

TEST(CSymbolNames, LLVMCDefinitionsStepAsideFromTheCRuntime) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
define void @_fini() {
  ret void
}
define i64 @_helper() {
  ret i64 0
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(lineAfter(Source, "/* _fini */").find(" fini("), NotFound)
      << Source;
  EXPECT_NE(Source.find(" _helper("), NotFound) << Source;
  EXPECT_EQ(Source.find("/* _helper */"), NotFound) << Source;
}

TEST(CSymbolNames, ANumberedDefinitionNamesItsSymbolAndItsCallsReachIt) {
  // Two files of a program each define a static helper; main calls the
  // second.
  const std::string Source =
      emitHighC({function("helper", 0x1100, {}), function("helper", 0x1200, {}),
                 function("main", 0x1300, {callStatement("helper", 0x1200)})},
                BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(lineAfter(Source, "/* helper */").find(" helper_2("), NotFound)
      << Source;
  EXPECT_NE(Source.find("helper_2();"), NotFound) << Source;
  // No other function stands for the second.
  EXPECT_EQ(Source.find("helper_1200"), NotFound) << Source;
}

TEST(CSymbolNames, AParameterMustNotHideATypeInTheSameSignature) {
  // The three parameters have one typedef. The second one's source name
  // shadows it before the third declaration, and the first suffix is taken.
  const auto Pointer = NdType::makePtr(NdType::makeNamedRecord("parcel"));
  const auto Word = NdType::makeInt(8, false);
  class Names : public NullDebugContext {
  public:
    FunctionSym Signature;
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      return Address == Signature.Addr ? std::optional(Signature)
                                       : std::nullopt;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  Debug.Signature.Name = "pick_payload";
  Debug.Signature.Addr = 0x1000;
  Debug.Signature.ReturnType = Word;
  Debug.Signature.Params = {
      {"parcel_2", Pointer}, {"parcel", Pointer}, {"other", Pointer}};

  for (bool FromDebug : {false, true}) {
    SCOPED_TRACE(FromDebug);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    auto *Context = FromDebug ? &Debug : nullptr;
    HighFunc Pick = function("pick_payload", 0x1000, {});
    if (!FromDebug) {
      Pick.SourceTypeHint.emplace();
      Pick.SourceTypeHint->ReturnType = Word;
    }
    const auto Registers =
        getTargetRegInfo(Arch::X64).integerParamRegs(BinaryFormat::ELF);
    for (const auto &[Name, Type] : Debug.Signature.Params) {
      const int I = static_cast<int>(Pick.Params.size());
      Pick.Params.push_back({FromDebug ? "arg" + std::to_string(I) : Name, Type,
                             Registers[I], I});
      if (!FromDebug)
        Pick.SourceTypeHint->Parameters.push_back({Name, Type});
    }
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = 1;
    Param.Size = 8;
    Pick.Body.back().RetVal = HighExpr::makeVar(Param, Pointer);
    std::string High;
    llvm::raw_string_ostream HighOS(High);
    ASSERT_TRUE(HighCEmitter().emit({Pick}, HighOS, Options, Context));

    llvm::LLVMContext C;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(R"(
target datalayout = "e-p:64:64"
define i64 @pick_payload(ptr %parcel_2, ptr %parcel, ptr %other) {
  %result = ptrtoint ptr %parcel to i64
  ret i64 %result
}
)",
                                            Diagnostic, C);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    auto &Function = *Module->getFunction("pick_payload");
    rewrite_source::setOriginalVA(Function, 0x1000);
    if (!FromDebug)
      for (auto &Arg : Function.args())
        writeLLVMSourcePointerParameter(Arg, Pointer);
    std::string LLVM;
    llvm::raw_string_ostream LLVMOS(LLVM);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, LLVMOS, Options, Context));

    for (const auto *Source : {&High, &LLVM}) {
      EXPECT_NE(
          Source->find("parcel* parcel_2, parcel* parcel_3, parcel* other"),
          NotFound)
          << *Source;
      source_call_execution_test::compileAndRun(*Source + R"(
struct parcel { int value; };
int main(void) {
  struct parcel values[3];
  return pick_payload(values, values+1, values+2) != (uintptr_t)(values+1);
}
)");
    }
  }
}

TEST(CSymbolNames, ACallToTheFirstOfSameNamedDefinitionsTakesItsPrototype) {
  // The first static helper takes one argument, though its call collected
  // three operands; the second helper holds the name's other definition.
  HighFunc First = function("helper", 0x1100, {});
  First.Params.push_back({"a0", NdType::makeInt(8, false)});
  std::vector<ExprPtr> Operands;
  for (uint64_t Value : {1, 2, 3})
    Operands.push_back(HighExpr::makeConst(Value, 8));
  const std::string Source = emitHighC(
      {First, function("helper", 0x1200, {}),
       function("main", 0x1300,
                {callStatement("helper", 0x1100, std::move(Operands))})},
      BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(lineAfter(Source, "/* helper */").find(" helper_2("), NotFound)
      << Source;
  EXPECT_NE(Source.find("helper(1);"), NotFound) << Source;
  EXPECT_EQ(Source.find("helper(1, 2"), NotFound) << Source;
}

TEST(CSymbolNames, LLVMCDeclaresCxxImportsByMangledName) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare i64 @_ZN3BarC1Ev(i64)
define i64 @_ZN3Foo3runEv(i64 %this) {
  %r = call i64 @_ZN3BarC1Ev(i64 %this)
  ret i64 %r
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(
      Source.find(
          "Bar_ctor(uint64_t) __asm__(\"_ZN3BarC1Ev\"); /* Bar::Bar() */"),
      NotFound)
      << Source;
  EXPECT_NE(Source.find("/* Foo::run() */\n"), NotFound) << Source;
  EXPECT_NE(Source.find(" Foo_run("), NotFound) << Source;
}

TEST(CSymbolNames, LLVMCNamesExternalSymbolsAsTheyLink) {
  // An ELF image's GOT mirror references its imports as data, and the code
  // calls them through those declarations; their underscores are part of
  // their names.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
@__cxa_atexit = external global i8
@slots = global [1 x i64] [i64 ptrtoint (ptr @__cxa_atexit to i64)]
define i64 @install(i64 %handler) {
  %r = call i64 @__cxa_atexit(i64 %handler, i64 0, i64 0)
  ret i64 %r
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("__cxa_atexit(handler, 0, 0)"), NotFound) << Source;
  // The slot holds the symbol's address, whichever kind of object it names.
  EXPECT_NE(Source.find("(void*)&__cxa_atexit"), NotFound) << Source;
  EXPECT_EQ(Source.find("_cxa_atexit"), Source.find("__cxa_atexit") + 1)
      << Source;
}

TEST(CSymbolNames, ElfCxxLabelsLinkToTheMangledDefinitions) {
#if !defined(__linux__)
  GTEST_SKIP() << "links an ELF program on the host";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // The stubs define the symbols by their mangled names, as a C++ library
  // would; the emitted C must reach each one through its label.
  const std::string Stubs = R"(
#include <stdint.h>
unsigned called;
int64_t Foo_run(void);
void _ZN3BarC1Ev(void) { called |= 1; }
void _ZN3BarC2Ei(int value) { if (value == 7) called |= 2; }
void _ZdlPv(void *pointer) { if (!pointer) called |= 4; }
void __nd_probe_hook(void) { called |= 8; }
int main(void) { Foo_run(); return called == 15 ? 0 : 1; }
)";
  const std::string Source =
      emitHighC(cxxCaller(""), BinaryFormat::ELF, Arch::X64);
  llvm::SmallString<128> SourcePath, StubPath, BinaryPath;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-c-names", "c", SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-c-names-stubs", "c",
                                                  StubPath));
  llvm::FileRemover RemoveStubs(StubPath);
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-c-names", "exe", BinaryPath));
  llvm::FileRemover RemoveBinary(BinaryPath);
  for (const auto &[Path, Text] : {std::pair{SourcePath.str(), Source},
                                   std::pair{StubPath.str(), Stubs}}) {
    std::error_code Error;
    llvm::raw_fd_ostream Out(Path, Error);
    ASSERT_FALSE(Error) << Error.message();
    Out << Text;
  }
  std::string Message;
  const int Compiled =
      llvm::sys::ExecuteAndWait(NEVERD_RUNTIME_FIXTURE_COMPILER,
                                {NEVERD_RUNTIME_FIXTURE_COMPILER, "-std=c11",
                                 "-w", SourcePath, StubPath, "-o", BinaryPath},
                                std::nullopt, {}, 60, 0, &Message);
  ASSERT_EQ(Compiled, 0) << Message << '\n' << Source;
  EXPECT_EQ(llvm::sys::ExecuteAndWait(BinaryPath, {BinaryPath}, std::nullopt,
                                      {}, 30, 0, &Message),
            0)
      << Message << '\n'
      << Source;
#endif
}

/// An executable image whose text holds `main` at 0x1150 and a handler.
BinaryImage startupImage() {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Segment Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 0x200;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(0x200, 0xC3);
  Img.Segments.push_back(std::move(Text));
  for (const auto &[Name, Addr] :
       {std::pair<const char *, va_t>{"main", 0x1150},
        {"on_exit_hook", 0x1180}}) {
    Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Addr;
    Sym.IsFunc = true;
    Img.Symbols.push_back(std::move(Sym));
  }
  return Img;
}

std::string emitWithImage(const std::vector<HighFunc> &Funcs,
                          const BinaryImage &Img) {
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  EXPECT_TRUE(HighCEmitter().emit(Funcs, OS, Options));
  return Text;
}

ExprPtr address(va_t Addr) {
  return HighExpr::makeConst(Addr, 8, ConstantAddressProvenance::Address);
}

TEST(CSymbolNames, StartupPassesMainThroughItsPrototype) {
  const BinaryImage Img = startupImage();
  std::vector<ExprPtr> Args{address(0x1150),
                            HighExpr::makeConst(1, 8),
                            HighExpr::makeConst(0x7000, 8),
                            HighExpr::makeConst(0, 8),
                            HighExpr::makeConst(0, 8),
                            HighExpr::makeConst(0, 8),
                            HighExpr::makeConst(0, 8)};
  const std::string Source = emitWithImage(
      {function("_start", 0x1000,
                {callStatement("__libc_start_main", 0x2000, Args)})},
      Img);
  // The routine no header declares has its C library prototype, and the
  // address of main reads as main's linker symbol, converted to the
  // parameter's type: the address alone gives main no C signature.
  EXPECT_NE(Source.find("extern int32_t __libc_start_main(int32_t (*)(int32_t, "
                        "char **, char **), int32_t, char **, void (*)(void), "
                        "void "
                        "(*)(void), void (*)(void), void *)"),
            NotFound)
      << Source;
  EXPECT_NE(
      Source.find("extern unsigned char neverd_code_main[] __asm__(\"main\");"),
      NotFound)
      << Source;
  EXPECT_EQ(Source.find("extern int main"), NotFound) << Source;
  EXPECT_NE(Source.find("__libc_start_main((int32_t (*)(int32_t, char **, "
                        "char **))neverd_code_main, 1, (char **)0x7000, 0, 0, "
                        "0, 0);"),
            NotFound)
      << Source;
  EXPECT_EQ(Source.find("0x1150"), NotFound) << Source;
  // Linking resolves ELF and glibc names, which only a Linux host has.
#ifdef __linux__
  source_call_execution_test::compileAndRun(
      Source + "int main(void) { return 0; }\n",
      {"-Werror=int-conversion", "-Werror=incompatible-pointer-types"});
#endif
}

TEST(CSymbolNames, FunctionAddressesReadAsTheirFunctions) {
  const BinaryImage Img = startupImage();
  // An unprototyped callee takes the function's address as its linker
  // symbol, which the address alone gives no C signature; a number equal to
  // its address stays a number.
  std::vector<HighFunc> Funcs{function(
      "install", 0x1000,
      {callStatement("register_hook", 0x2000, {address(0x1180)}),
       callStatement("register_hook", 0x2000,
                     {HighExpr::makeConst(
                         0x1180, 8, ConstantAddressProvenance::Scalar)})})};
  const std::string Source = emitWithImage(Funcs, Img);
  EXPECT_NE(Source.find("extern unsigned char neverd_code_on_exit_hook[] "
                        "__asm__(\"on_exit_hook\");"),
            NotFound)
      << Source;
  EXPECT_EQ(Source.find("extern int on_exit_hook"), NotFound) << Source;
  EXPECT_NE(Source.find("register_hook(neverd_code_on_exit_hook);"), NotFound)
      << Source;
  EXPECT_NE(Source.find("register_hook((uint64_t)0x1180);"), NotFound)
      << Source;
}

TEST(CSymbolNames, AddressOfOmittedCallbackDoesNotLinkToItsNamesake) {
  BinaryImage Image = startupImage();
  for (auto &Sym : Image.Symbols)
    Sym.Name = "helper";
  for (Arch Target : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(Target));
    Image.Arch = Target;
    Image.Bits = Target == Arch::X86 ? Bitness::Bits32 : Bitness::Bits64;
    CEmitterOptions Options;
    Options.TheArch = Target;
    Options.Format = Image.Format;
    Options.Image = &Image;
    auto Pointer = [&](va_t Entry) {
      return HighExpr::makeConst(Entry, Target == Arch::X86 ? 4 : 8,
                                 ConstantAddressProvenance::Address);
    };
    // Both callbacks can also be external to this unit.
    const auto Both =
        function("install", 0x1000,
                 {callStatement("set_hooks", 0x2000,
                                {Pointer(0x1150), Pointer(0x1180)})});
    std::string BothSource;
    llvm::raw_string_ostream BothOS(BothSource);
    ASSERT_TRUE(HighCEmitter().emit({Both}, BothOS, Options));
    EXPECT_NE(BothSource.find("__asm__(\"helper_1150\");"), NotFound)
        << BothSource;
    EXPECT_NE(BothSource.find("__asm__(\"helper_1180\");"), NotFound)
        << BothSource;
    EXPECT_EQ(BothSource.find("__asm__(\"helper\");"), NotFound) << BothSource;
    for (bool First : {false, true}) {
      SCOPED_TRACE(First);
      // The omitted function can occur on either side of the selected one.
      const va_t Local = First ? 0x1150 : 0x1180;
      const va_t Remote = First ? 0x1180 : 0x1150;
      const std::string Link = First ? "helper_1180" : "helper_1150";
      const auto Set =
          function("install", 0x1000,
                   {callStatement("set_hooks", 0x2000,
                                  {Pointer(Local), Pointer(Remote)})});
      const auto Defined = function("helper", Local, {});
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(HighCEmitter().emit({Set, Defined}, OS, Options));
      EXPECT_NE(Source.find("set_hooks(helper, neverd_code_" + Link + ");"),
                NotFound)
          << Source;
      EXPECT_NE(Source.find("__asm__(\"" + Link + "\");"), NotFound) << Source;
      EXPECT_EQ(Source.find("__asm__(\"helper\");"), NotFound) << Source;
    }
  }
}

TEST(CSymbolNames, OmittedCallbackDoesNotLinkToAFileLocalObject) {
  BinaryImage Image = startupImage();
  // Another file's static object can share the callback's linker spelling.
  Image.Symbols.push_back({"on_exit_hook", 0x2200, 8});
  const auto Install =
      function("install", 0x1000,
               {callStatement("register_hook", 0x2000, {address(0x1180)})});
  const std::string Source = emitWithImage({Install}, Image);
  EXPECT_NE(Source.find("__asm__(\"on_exit_hook_1180\");"), NotFound) << Source;
  EXPECT_EQ(Source.find("__asm__(\"on_exit_hook\");"), NotFound) << Source;
  EXPECT_NE(Source.find("register_hook(neverd_code_on_exit_hook_1180);"),
            NotFound)
      << Source;
}

TEST(CSymbolNames, AResolvedImportCellNamesTheCalleeNotAnotherDefinition) {
  BinaryImage Image = startupImage();
  Segment Data;
  Data.Name = ".got";
  Data.VA = 0x2000;
  Data.Size = 8;
  Data.Flags = SegmentFlags::Readable;
  Data.Data.resize(Data.Size);
  Image.Segments.push_back(std::move(Data));
  // The symbol is at the function, not the address of the loaded pointer.
  const auto Invoke =
      function("invoke", 0x1000, {callStatement("on_exit_hook", 0x2000)});
  const auto Check = [&](llvm::StringRef Name) {
    const std::string Source = emitWithImage({Invoke}, Image);
    EXPECT_NE(Source.find("    " + Name.str() + "();"), NotFound) << Source;
  };
  ASSERT_TRUE(Image.recordImportStorageSlot(0x2000, "on_exit_hook", 0,
                                            ImportStorageEvidence::LoaderBind));
  Check("on_exit_hook");
  auto &Slot = Image.ImportStorageSlots.at(0x2000);
  Slot.Addend = 1;
  Check("on_exit_hook_2000");
  Slot.Addend = 0;
  Slot.Name = "other_hook";
  Check("on_exit_hook_2000");
  Slot.Name = "on_exit_hook";
  Image.ConflictingImportStorageSlots.insert(0x2000);
  Check("on_exit_hook_2000");
}

TEST(CSymbolNames, AFunctionWhoseAddressIsTakenIsDeclaredBeforeTheUse) {
  const BinaryImage Img = startupImage();
  // install passes on_exit_hook, whose body prints after it.
  const std::string Source = emitWithImage(
      {function("install", 0x1000,
                {callStatement("register_hook", 0x2000, {address(0x1180)})}),
       function("on_exit_hook", 0x1180, {})},
      Img);
  const size_t Declared = Source.find(" on_exit_hook(void);");
  const size_t Used = Source.find("register_hook(on_exit_hook);");
  ASSERT_NE(Declared, NotFound) << Source;
  ASSERT_NE(Used, NotFound) << Source;
  EXPECT_LT(Declared, Used) << Source;
  EXPECT_EQ(Source.find("extern int on_exit_hook"), NotFound) << Source;
  source_call_execution_test::compileAndRun(
      Source + "int register_hook(void *Hook) { return Hook == 0; }\n"
               "int main(void) { return (int)install(); }\n",
      {"-Werror=int-conversion", "-Werror=incompatible-pointer-types"});
}

TEST(CSymbolNames, PosixRoutinesTheArityTablesNameTakeTheirHeaders) {
  // Declared `extern int`, popen lost the upper half of its FILE * and
  // drand48 read its double from the integer register.
  const std::string Source =
      emitHighC({function("run", 0x1000,
                          {callStatement("popen", 0x2000,
                                         {HighExpr::makeConst(0, 8),
                                          HighExpr::makeConst(0, 8)}),
                           callStatement("drand48", 0x2010),
                           callStatement("srandom", 0x2020,
                                         {HighExpr::makeConst(1, 4)})})},
                BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(Source.find("#include <stdio.h>"), NotFound) << Source;
  EXPECT_NE(Source.find("#include <stdlib.h>"), NotFound) << Source;
  EXPECT_EQ(Source.find("extern int popen"), NotFound) << Source;
  EXPECT_EQ(Source.find("extern int drand48"), NotFound) << Source;
  EXPECT_EQ(Source.find("extern int srandom"), NotFound) << Source;
}

/// A function returning the result of the call \p Call, an integer.
HighFunc returnsCall(const char *Name, va_t Entry, ExprPtr Call) {
  Call->Type = NdType::makeInt(8, false);
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = std::move(Call);
  HighFunc F;
  F.Name = Name;
  F.Entry = Entry;
  F.ReturnType = NdType::makeInt(8, false);
  F.Body.push_back(std::move(Return));
  return F;
}

std::string emitFor(const std::vector<HighFunc> &Funcs, BinaryFormat Format,
                    Arch Target, const BinaryImage *Img = nullptr) {
  CEmitterOptions Options;
  Options.TheArch = Target;
  Options.Format = Format;
  Options.Image = Img;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  EXPECT_TRUE(HighCEmitter().emit(Funcs, OS, Options));
  return Text;
}

TEST(CSymbolNames, CxxRuntimeRoutinesTakeTheirPrototypes) {
  const BinaryImage Img = startupImage();
  // A static object's destructor registers through __cxa_atexit, which no
  // header declares: the destructor's address passes as its linker symbol,
  // converted to the parameter's type.
  const std::string Source = emitWithImage(
      {function("install", 0x1000,
                {callStatement("__cxa_atexit", 0x2000,
                               {address(0x1180), HighExpr::makeConst(0, 8),
                                HighExpr::makeConst(0, 8)}),
                 callStatement("__cxa_end_catch", 0x2010)})},
      Img);
  EXPECT_NE(Source.find("extern int32_t __cxa_atexit(void (*)(void *), void *, "
                        "void *);"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("extern void __cxa_end_catch(void);"), NotFound)
      << Source;
  EXPECT_NE(Source.find("__cxa_atexit((void (*)(void *))neverd_code_on_exit_"
                        "hook, 0, 0);"),
            NotFound)
      << Source;
  // Linking resolves ELF and glibc names, which only a Linux host has.
#ifdef __linux__
  source_call_execution_test::compileAndRun(
      Source + "int on_exit_hook(void *Object) { return Object != 0; }\n"
               "void __cxa_end_catch(void) {}\n"
               "int main(void) { return (int)install(); }\n",
      {"-Werror=int-conversion", "-Werror=incompatible-pointer-types"});
#endif
}

TEST(CSymbolNames, APointerResultKeepsTheMachineInteger) {
  // __errno_location returns a pointer: declared `int` it lost the upper half
  // of the thread's errno address.
  const std::string Source =
      emitFor({returnsCall("errno_slot", 0x1000,
                           HighExpr::makeCall("__errno_location", 0x2000, {}))},
              BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(Source.find("extern int32_t *__errno_location(void);"), NotFound)
      << Source;
  EXPECT_NE(Source.find("return (uintptr_t)__errno_location();"), NotFound)
      << Source;
  // Linking resolves ELF and glibc names, which only a Linux host has.
#ifdef __linux__
  source_call_execution_test::compileAndRun(
      Source + "int main(void) {\n"
               "  int *Errno = (int *)errno_slot();\n"
               "  *Errno = 7;\n"
               "  return *Errno == 7 ? 0 : 1;\n"
               "}\n",
      {"-Werror=int-conversion", "-Werror=incompatible-pointer-types"});
#endif
}

TEST(CSymbolNames, HeaderFunctionsTakeFunctionsAsTheirParameterTypes) {
  const BinaryImage Img = startupImage();
  // qsort's header declares its comparison `int (*)(const void *, const void
  // *)`; a recovered function's own signature is not that type.
  const std::string Source = emitWithImage(
      {function(
           "sort_none", 0x1000,
           {callStatement("qsort", 0x2000,
                          {HighExpr::makeConst(0, 8), HighExpr::makeConst(0, 8),
                           HighExpr::makeConst(4, 8), address(0x1180)})}),
       function("on_exit_hook", 0x1180, {})},
      Img);
  EXPECT_NE(Source.find("qsort((uint64_t)0, (uint64_t)0, (uint64_t)4, (int "
                        "(*)(const void *, const void *))on_exit_hook);"),
            NotFound)
      << Source;
  source_call_execution_test::compileAndRun(
      Source + "int main(void) { return (int)sort_none(); }\n",
      {"-Werror=int-conversion", "-Werror=incompatible-pointer-types"});
}

TEST(CSymbolNames, WindowsRuntimeRoutinesTakeTheirPrototypesOnlyInPE) {
  const std::vector<HighFunc> Funcs{function(
      "startup", 0x1000,
      {callStatement(
           "_initterm", 0x2000,
           {HighExpr::makeConst(0x3000, 8), HighExpr::makeConst(0x3010, 8)}),
       callStatement("_lock", 0x2010,
                     {HighExpr::makeConst(1, 4), HighExpr::makeConst(2, 4)})})};
  const std::string PE = emitFor(Funcs, BinaryFormat::COFF, Arch::X64);
  EXPECT_NE(PE.find("extern void _initterm(void (**)(void), void "
                    "(**)(void));"),
            NotFound)
      << PE;
  EXPECT_NE(PE.find("_initterm((void (**)(void))0x3000, (void "
                    "(**)(void))0x3010);"),
            NotFound)
      << PE;
  EXPECT_NE(PE.find("extern void _lock(int32_t);"), NotFound) << PE;
  // An ELF `_lock` is a routine of its own: both arguments stay.
  const std::string ELF = emitFor(Funcs, BinaryFormat::ELF, Arch::X64);
  EXPECT_EQ(ELF.find("_initterm(void (**)"), NotFound) << ELF;
  EXPECT_NE(ELF.find("_lock(1, 2);"), NotFound) << ELF;
}

TEST(CSymbolNames, ASpecialMemberTheUnitDefinesTakesItsOwnParameters) {
  // A PE program's Counter::~Counter() is named like an MSVC special member,
  // whose synthetic prototype takes `Counter *this`.  Defined here with the
  // integer parameter its lift recovered, it takes that integer: a call
  // passes no pointer to a record nothing declares, and the local it is
  // passed keeps the integer type.
  const TypeRef U64 = NdType::makeInt(8, false);
  MedVar Object;
  Object.Kind = MedVar::Temp;
  Object.TheArch = Arch::X64;
  Object.Id = 3;
  Object.SSAVer = 1;
  Object.Size = 8;
  HighStmt Take;
  Take.Kind = StmtKind::Assign;
  Take.Dst = HighExpr::makeVar(Object, U64);
  Take.Val = HighExpr::makeCall("produce", 0x3000, {});
  const HighFunc Run = function(
      "run", 0x1000,
      {Take,
       callStatement("Counter_dtor", 0x2000, {HighExpr::makeVar(Object, U64)}),
       callStatement("Counter_dtor", 0x2000,
                     {HighExpr::makeConst(0x4010, 8)})});
  HighFunc Dtor = function("Counter_dtor", 0x2000, {});
  Dtor.Params = {{"arg0", NdType::makeInt(8)}};
  const std::string Defined =
      emitHighC({Run, Dtor}, BinaryFormat::COFF, Arch::X64);
  EXPECT_EQ(Defined.find("Counter*"), NotFound) << Defined;
  EXPECT_EQ(Defined.find("Counter *"), NotFound) << Defined;
  EXPECT_NE(Defined.find("Counter_dtor(0x4010);"), NotFound) << Defined;
  // A special member the unit only calls keeps the synthetic prototype, and
  // the unit declares its record.
  const std::string Called = emitHighC({Run}, BinaryFormat::COFF, Arch::X64);
  EXPECT_NE(Called.find("typedef struct Counter Counter;"), NotFound) << Called;
  EXPECT_NE(Called.find("Counter_dtor((Counter*)(uintptr_t)0x4010);"), NotFound)
      << Called;
}

TEST(CSymbolNames, ACallPassesASpecialMembersThisItsCalleeNeverReads) {
  // MSVC's Cleanup::~Cleanup() of a class with nothing to destroy reads no
  // `this`, so its call passes none; its synthetic prototype declares one,
  // which C requires: the call passes zero for it (cl /Od, FH4 fixture).
  const HighFunc Run =
      function("run", 0x1000, {callStatement("Counter_dtor", 0x2000, {})});
  const std::string Called = emitHighC({Run}, BinaryFormat::COFF, Arch::X64);
  EXPECT_NE(Called.find("Counter_dtor(Counter* this)"), NotFound) << Called;
  EXPECT_NE(Called.find("Counter_dtor(0);"), NotFound) << Called;
  source_call_execution_test::checkSyntax(Called);
}

TEST(CSymbolNames, WindowsAPIRoutinesAreStdcallOn32BitX86) {
  const std::vector<HighFunc> Funcs{
      function("install", 0x1000,
               {callStatement("SetUnhandledExceptionFilter", 0x2000,
                              {HighExpr::makeConst(0, 4)})})};
  const std::string X86 = emitFor(Funcs, BinaryFormat::COFF, Arch::X86);
  EXPECT_NE(X86.find("extern __attribute__((stdcall)) void "
                     "*SetUnhandledExceptionFilter(int32_t "
                     "(__attribute__((stdcall)) *)(void *));"),
            NotFound)
      << X86;
  const std::string X64 = emitFor(Funcs, BinaryFormat::COFF, Arch::X64);
  EXPECT_NE(X64.find("extern void *SetUnhandledExceptionFilter(int32_t "
                     "(*)(void *));"),
            NotFound)
      << X64;
}

TEST(CSymbolNames, Win32ExceptionRuntimeKeepsTheCalleeCleanup) {
  const auto Word = [] { return HighExpr::makeConst(0, 4); };
  const auto Func =
      function("dispatch", 0x1000,
               {callStatement("_seh_longjmp_unwind", 0x2000, {Word()}),
                callStatement("_seh_longjmp_unwind4", 0x2100, {Word()}),
                callStatement("_CxxThrowException", 0x2200, {Word(), Word()})});
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X86;
  for (const auto &Stmt : Func.Body) {
    if (!Stmt.CallExpr)
      continue;
    Import Imp;
    Imp.Name = Stmt.CallExpr->CallTarget;
    Imp.IATAddr = Stmt.CallExpr->CallAddr;
    Image.Imports.push_back(std::move(Imp));
  }
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  Options.StructuredExceptionSyntax = false;
  std::string X86;
  llvm::raw_string_ostream OS(X86);
  ASSERT_TRUE(HighCEmitter().emit({Func}, OS, Options));
  EXPECT_NE(
      X86.find("__attribute__((stdcall)) void _seh_longjmp_unwind(void *)"),
      NotFound)
      << X86;
  EXPECT_NE(
      X86.find("__attribute__((stdcall)) void _seh_longjmp_unwind4(void *)"),
      NotFound)
      << X86;
  EXPECT_NE(
      X86.find(
          "__attribute__((stdcall)) void _CxxThrowException(void *, void *)"),
      NotFound)
      << X86;
}

TEST(CSymbolNames, FortifiedRoutinesAreVariadicWhereGlibcDeclaresThem) {
  const std::string Source =
      emitFor({function("report", 0x1000,
                        {callStatement("__printf_chk", 0x2000,
                                       {HighExpr::makeConst(1, 4),
                                        HighExpr::makeConst(0, 8),
                                        HighExpr::makeConst(5, 4)})})},
              BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(
      Source.find("extern int32_t __printf_chk(int32_t, const char *, ...);"),
      NotFound)
      << Source;
  EXPECT_NE(Source.find("__printf_chk(1, 0, 5);"), NotFound) << Source;
}

TEST(CSymbolNames, ACallMadeForItsEffectKeepsItsOwnType) {
  // Only a result something reads converts to the machine's integer.
  const std::string Source =
      emitFor({function("touch_errno", 0x1000,
                        {callStatement("__errno_location", 0x2000)})},
              BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(Source.find("    __errno_location();"), NotFound) << Source;
  EXPECT_EQ(Source.find("(uintptr_t)__errno_location"), NotFound) << Source;
}

TEST(CSymbolNames, AVoidRoutineLeavesNoResult) {
  // A PLT stub returns what the routine it jumps to returns, and
  // __cxa_finalize returns nothing: the result register holds no value, and
  // the stub returns nothing either.
  MedVar Result;
  Result.Kind = MedVar::Temp;
  Result.TheArch = Arch::X64;
  Result.Id = 3;
  Result.SSAVer = 1;
  Result.Size = 8;
  const TypeRef U64 = NdType::makeInt(8, false);
  HighStmt Assign;
  Assign.Kind = StmtKind::Assign;
  Assign.Dst = HighExpr::makeVar(Result, U64);
  Assign.Val =
      HighExpr::makeCall("__cxa_finalize", 0x2000, {HighExpr::makeConst(0, 8)});
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeVar(Result, U64);
  HighFunc Stub;
  Stub.Name = "finalize_stub";
  Stub.Entry = 0x1000;
  Stub.ReturnType = U64;
  Stub.Body = {Assign, Return};
  // MedIR settles that the stub returns no value (settleReturnContracts);
  // this HighIR stands for its outcome.
  Stub.ReturnsNoValue = true;
  const std::string Source = emitFor({Stub}, BinaryFormat::ELF, Arch::X64);
  EXPECT_NE(Source.find("extern void __cxa_finalize(void *);"), NotFound)
      << Source;
  EXPECT_NE(Source.find("    __cxa_finalize(0);"), NotFound) << Source;
  EXPECT_EQ(Source.find("= __cxa_finalize"), NotFound) << Source;
  EXPECT_EQ(Source.find("(int64_t)__cxa_finalize"), NotFound) << Source;
  EXPECT_NE(Source.find("void finalize_stub(void) {"), NotFound) << Source;
  EXPECT_EQ(Source.find("unknown"), NotFound) << Source;
}

/// main.main calls two instances of one Rust generic, a Go method, an
/// Objective-C method, a GCC clone, a C function and a C++ function that read
/// alike, and a symbol C reserves.
std::vector<HighFunc> otherLanguageCaller() {
  return {function(
      "main.main", 0x1000,
      {callStatement("_RINvNtCs4NRVxsYgnAr_4core3ptr9drop_glueNtNtCscdodAO9FK5_"
                     "5alloc6string6StringECs8vGhbR5OvgK_13rust_eh_probe",
                     0x2000),
       callStatement("_RINvNtCs4NRVxsYgnAr_4core3ptr9drop_glueNtNtCscdodAO9FK5_"
                     "5alloc3vec3VecECs8vGhbR5OvgK_13rust_eh_probe",
                     0x2010),
       callStatement("fmt.(*pp).doPrintf", 0x2020),
       callStatement("-[NSString length]", 0x2030),
       callStatement("foo.constprop.0", 0x2040),
       callStatement("_Z3foov", 0x2050), callStatement("foo", 0x2060),
       callStatement("int", 0x2070), callStatement("__func__", 0x2080)})};
}

TEST(CSymbolNames, OtherLanguagesReadByTheirPathsAndLinkByTheirSymbols) {
  const std::string Source =
      emitHighC(otherLanguageCaller(), BinaryFormat::ELF, Arch::X64);
  // The definition reads by its path and names its symbol above.
  EXPECT_NE(Source.find("/* main.main */\n"), NotFound) << Source;
  EXPECT_NE(Source.find(" main_main("), NotFound) << Source;
  // Two instances of one generic stay distinct, each linking by its symbol
  // and read in Rust.
  EXPECT_NE(Source.find("core_ptr_drop_glue() __asm__(\"_RINvNtCs4NRVxsYgnAr_"
                        "4core3ptr9drop_glueNtNtCscdodAO9FK5_5alloc6string6S"
                        "tringECs8vGhbR5OvgK_13rust_eh_probe\"); /* core::ptr"
                        "::drop_glue::<alloc::string::String> */"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("core_ptr_drop_glue_2() __asm__("), NotFound) << Source;
  EXPECT_NE(Source.find("core_ptr_drop_glue();"), NotFound) << Source;
  EXPECT_NE(Source.find("core_ptr_drop_glue_2();"), NotFound) << Source;
  // A name its label already spells takes no comment.
  EXPECT_NE(Source.find("fmt_pp_doPrintf() __asm__(\"fmt.(*pp).doPrintf\");\n"),
            NotFound)
      << Source;
  EXPECT_NE(
      Source.find("_i_NSString__length() __asm__(\"-[NSString length]\");\n"),
      NotFound)
      << Source;
  EXPECT_NE(Source.find("foo_constprop_0() __asm__(\"foo.constprop.0\");\n"),
            NotFound)
      << Source;
  // The C function keeps its name, and the C++ function that reads like it
  // and a name C reserves link by their symbols.
  EXPECT_NE(Source.find("foo_2() __asm__(\"_Z3foov\"); /* foo() */"), NotFound)
      << Source;
  EXPECT_NE(Source.find("extern int foo();"), NotFound) << Source;
  EXPECT_NE(Source.find("nd_int() __asm__(\"int\");\n"), NotFound) << Source;
  // As does one C predefines in every function, which no declaration can
  // name.
  EXPECT_NE(Source.find("nd___func__() __asm__(\"__func__\");\n"), NotFound)
      << Source;
  // No byte of a name is escaped.
  EXPECT_EQ(Source.find("_x2E_"), NotFound) << Source;
}

TEST(CSymbolNames, LLVMCDeclaresOtherLanguagesByTheirSymbols) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare i64 @"fmt.(*pp).doPrintf"(i64)
declare i64 @_ZN4core3fmt5write17h0123456789abcdefE(i64)
define i64 @"main.main"(i64 %p) {
  %a = call i64 @"fmt.(*pp).doPrintf"(i64 %p)
  %b = call i64 @_ZN4core3fmt5write17h0123456789abcdefE(i64 %a)
  ret i64 %b
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Source.find("fmt_pp_doPrintf(uint64_t) "
                        "__asm__(\"fmt.(*pp).doPrintf\");\n"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("core_fmt_write(uint64_t) __asm__(\"_ZN4core3fmt5write"
                        "17h0123456789abcdefE\"); /* core::fmt::write */"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("/* main.main */\n"), NotFound) << Source;
  EXPECT_NE(Source.find(" main_main("), NotFound) << Source;
}

TEST(CSymbolNames, MicrosoftNamesAreTheirOwnSymbolsOn32BitWindows) {
  // A C name takes the underscore 32-bit Windows adds; a decorated C++ or
  // fastcall name is the symbol already.
  EXPECT_EQ(symbolOfCName("printf", BinaryFormat::COFF, Arch::X86), "_printf");
  EXPECT_EQ(symbolOfCName("?f@@YAXXZ", BinaryFormat::COFF, Arch::X86),
            "?f@@YAXXZ");
  EXPECT_EQ(symbolOfCName("@f@8", BinaryFormat::COFF, Arch::X86), "@f@8");
  EXPECT_EQ(symbolOfCName("?f@@YAXXZ", BinaryFormat::COFF, Arch::X64),
            "?f@@YAXXZ");
}

/// A 32-bit PE whose import directory lists msvcrt's `_initterm`, `_exit`
/// and `exit`, in slots 0x2000, 0x2004 and 0x2008.
BinaryImage msvcrtImports() {
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Format = BinaryFormat::COFF;
  for (const auto &[Name, Slot] :
       {std::pair{"_initterm", 0x2000}, std::pair{"_exit", 0x2004},
        std::pair{"exit", 0x2008}}) {
    Import Imp;
    Imp.Module = "msvcrt.dll";
    Imp.Name = Name;
    Imp.IATAddr = Slot;
    Img.Imports.push_back(std::move(Imp));
  }
  return Img;
}

TEST(CSymbolNames, StdioImportSlotKeepsItsLinkName) {
  // MinGW's stdio.h can already declare the import slot of _iob as a
  // pointer to an array of FILE. Our own data declaration needs a different
  // C name but still links to that exact slot, including the i386 underscore.
  for (Arch Target : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(Target));
    BinaryImage Img;
    Img.Arch = Target;
    Img.Bits = Target == Arch::X86 ? Bitness::Bits32 : Bitness::Bits64;
    Img.Format = BinaryFormat::COFF;
    const uint16_t Bytes = Img.getPointerSize();
    for (auto [Name, Slot] :
         {std::pair{"_iob", 0x2000}, std::pair{"puts", 0x2010}}) {
      Import I;
      I.Module = "msvcrt.dll";
      I.Name = Name;
      I.IATAddr = Slot;
      Img.Imports.push_back(std::move(I));
    }
    HighFunc F = function(
        "streams", 0x1000,
        {callStatement("puts", 0x2010, {HighExpr::makeConst(0x3000, Bytes)})});
    F.ReturnType = NdType::makeInt(Bytes, false);
    F.Body.back().RetVal =
        HighExpr::makeLoad(HighExpr::makeConst(0x2000, Bytes), F.ReturnType);
    const std::string C = emitFor({F}, Img.Format, Target, &Img);
    EXPECT_NE(C.find("#include <stdio.h>"), NotFound) << C;
    const char *Link = Target == Arch::X86 ? "__imp___iob" : "__imp__iob";
    EXPECT_NE(C.find(std::string("__asm__(\"") + Link + "\")"), NotFound) << C;
  }
}

TEST(CSymbolNames, ImportsKeepTheirCNamesOn32BitWindows) {
  // An import directory lists export names, which are C names: msvcrt's
  // `_initterm` is not `initterm`, and its `_exit` is not `exit`.  A COFF
  // symbol carries the underscore: the thunk `__amsg_exit` is `_amsg_exit`.
  const BinaryImage Img = msvcrtImports();
  const std::vector<HighFunc> Funcs{
      function("start", 0x1000,
               {callStatement("_initterm", 0x2000,
                              {HighExpr::makeConst(0x3000, 4),
                               HighExpr::makeConst(0x3010, 4)})}),
      function("quick", 0x1100,
               {callStatement("_exit", 0x2004, {HighExpr::makeConst(1, 4)})}),
      function("normal", 0x1200,
               {callStatement("exit", 0x2008, {HighExpr::makeConst(0, 4)})}),
      function(
          "fatal", 0x1300,
          {callStatement("__amsg_exit", 0x4000, {HighExpr::makeConst(2, 4)})})};
  const std::string Source =
      emitFor(Funcs, BinaryFormat::COFF, Arch::X86, &Img);
  EXPECT_NE(Source.find("_initterm((void (**)(void))0x3000"), NotFound)
      << Source;
  EXPECT_NE(Source.find("_exit(1);"), NotFound) << Source;
  EXPECT_NE(Source.find("#include <stdlib.h>"), NotFound) << Source;
  EXPECT_EQ(Source.find("unistd.h"), NotFound) << Source;
  EXPECT_NE(Source.find(" exit(0);"), NotFound) << Source;
  EXPECT_NE(Source.find(" _amsg_exit(2);"), NotFound) << Source;
  for (const char *Wrong : {" initterm(", "__amsg_exit("})
    EXPECT_EQ(Source.find(Wrong), NotFound) << Wrong << "\n" << Source;
}

TEST(CSymbolNames, LLVMCImportsKeepTheirCNamesOn32BitWindows) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
declare void @_initterm(i32, i32)
declare void @__amsg_exit(i32)
declare void @_exit(i32)
define void @start() {
  call void @_initterm(i32 12288, i32 12304)
  call void @__amsg_exit(i32 2)
  call void @_exit(i32 1)
  ret void
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  const BinaryImage Img = msvcrtImports();
  CEmitterOptions Options;
  Options.TheArch = Arch::X86;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Img));
  // The import keeps its C name; the symbol `__amsg_exit` reads as C.
  EXPECT_NE(Source.find(" _initterm("), NotFound) << Source;
  EXPECT_EQ(Source.find(" initterm("), NotFound) << Source;
  EXPECT_NE(Source.find(" _amsg_exit("), NotFound) << Source;
  EXPECT_NE(Source.find("#include <stdlib.h>"), NotFound) << Source;
  EXPECT_EQ(Source.find("unistd.h"), NotFound) << Source;
}

TEST(CSymbolNames, WindowsStdioCopiesDoNotRedefineHeaderFunctions) {
  const std::vector<HighFunc> Funcs{
      function("_vfwscanf_l", 0x1100, {}),
      function("__stdio_common_vfwprintf_p", 0x1200, {}),
      function("_vfwscanf_local", 0x1300, {})};
  const std::string Source = emitFor(Funcs, BinaryFormat::COFF, Arch::X64);
  EXPECT_NE(Source.find("_vfwscanf_l_1100("), NotFound) << Source;
  EXPECT_NE(Source.find("__stdio_common_vfwprintf_p_1200("), NotFound)
      << Source;
  EXPECT_NE(Source.find("_vfwscanf_local("), NotFound) << Source;
}

/// A thunk \p Name at 0x1000 that returns the call of its two parameters
/// through the import slot 0x2000, as `jmp [slot]` lifts.
HighFunc slotThunk(const char *Name, const char *ImportName, Arch Target) {
  const uint16_t Bytes = Target == Arch::X86 ? 4 : 8;
  std::vector<ExprPtr> Args;
  for (int I = 0; I < 2; ++I) {
    MedVar Var;
    Var.Kind = MedVar::Param;
    Var.Id = I;
    Var.Size = Bytes;
    Var.TheArch = Target;
    Args.push_back(HighExpr::makeVar(Var, NdType::makeInt(Bytes)));
  }
  HighFunc F;
  F.Name = Name;
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(Bytes, false);
  F.Params = {{"arg0", NdType::makeInt(Bytes)},
              {"arg1", NdType::makeInt(Bytes)}};
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeCall(ImportName, 0x2000, std::move(Args));
  F.Body = {Return};
  return F;
}

TEST(CSymbolNames, AThunkNamedLikeItsImportCallsThroughTheSlot) {
  // A thunk the linker names like its import, `calloc: jmp [__imp_calloc]`,
  // does not call itself: it calls through the slot the loader binds, which
  // C declares as a function pointer named as the linker names the slot.
  // It returns what calloc returns; _initterm returns nothing, and neither
  // does its thunk.
  for (const auto &[Target, Thunk, ImportName, Slot, ReturnsValue] :
       {std::tuple{Arch::X64, "calloc", "calloc", "__imp_calloc", true},
        std::tuple{Arch::X86, "__initterm", "_initterm", "_imp___initterm",
                   false}}) {
    SCOPED_TRACE(Slot);
    BinaryImage Img;
    Img.Arch = Target;
    Img.Format = BinaryFormat::COFF;
    Import Imp;
    Imp.Module = "msvcrt.dll";
    Imp.Name = ImportName;
    Imp.IATAddr = 0x2000;
    Img.Imports.push_back(std::move(Imp));
    // MedIR settles whether the thunk returns a value
    // (settleReturnContracts); this HighIR stands for its outcome.
    HighFunc ThunkFunc = slotThunk(Thunk, ImportName, Target);
    ThunkFunc.ReturnsNoValue = !ReturnsValue;
    const std::string Source =
        emitFor({ThunkFunc}, BinaryFormat::COFF, Target, &Img);
    // The thunk calls through the slot, declared as a function pointer, and
    // never calls itself.
    EXPECT_NE(Source.find("(*" + std::string(Slot) + ")("), NotFound) << Source;
    EXPECT_EQ(Source.find("return " + std::string(Slot) + "(") != NotFound,
              ReturnsValue)
        << Source;
    if (!ReturnsValue) {
      // The image's own body under a header routine's name takes its
      // address, as LLVM-C names it (copiesHeaderRoutine).
      EXPECT_NE(
          Source.find("void " +
                      cNameOfSymbol(Thunk, BinaryFormat::COFF, Target).str() +
                      "_1000("),
          NotFound)
          << Source;
      EXPECT_NE(Source.find("    " + std::string(Slot) + "("), NotFound)
          << Source;
    }
    EXPECT_EQ(Source.find(
                  "return " +
                  cNameOfSymbol(Thunk, BinaryFormat::COFF, Target).str() + "("),
              NotFound)
        << Source;
  }
}

TEST(CSymbolNames, Win32ImportSlotLinksWithTheStdcallByteCount) {
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Format = BinaryFormat::COFF;
  Segment Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 0x100;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(0x100, 0xC3);
  Img.Segments.push_back(std::move(Text));
  Import Imp;
  Imp.Module = "KERNEL32.dll";
  Imp.Name = "TerminateProcess";
  Imp.IATAddr = 0x2000;
  Img.Imports.push_back(Imp);
  ASSERT_TRUE(Img.recordImportStub(0x1000, 0));
  const auto Source = [&]() {
    auto Thunk = slotThunk("_TerminateProcess", Imp.Name.c_str(), Arch::X86);
    return emitFor({Thunk}, Img.Format, Img.Arch, &Img);
  };
  const std::string C = Source();
  // The import library also defines _TerminateProcess@8. The translated
  // stub has its own identity and still goes through the imported pointer.
  EXPECT_NE(C.find("TerminateProcess_1000("), NotFound) << C;
  EXPECT_NE(C.find("(*_imp__TerminateProcess)("), NotFound) << C;
  EXPECT_NE(C.find("__asm__(\"__imp__TerminateProcess@8\")"), NotFound) << C;
  EXPECT_NE(C.find("return _imp__TerminateProcess((void *)arg0, arg1)"),
            NotFound)
      << C;
  EXPECT_EQ(C.find("extern __attribute__((stdcall)) int32_t TerminateProcess("),
            NotFound)
      << C;

  // A real symbol takes precedence over the API table. A library may
  // supply its own slot whose name carries no byte count.
  Symbol Named;
  Named.Name = "__imp__other_TerminateProcess";
  Named.Addr = Imp.IATAddr;
  Img.Symbols.push_back(Named);
  const auto Other = Source();
  EXPECT_NE(Other.find("(*_imp__other_TerminateProcess)("), NotFound) << Other;
  EXPECT_EQ(Other.find("__imp__TerminateProcess@8"), NotFound) << Other;

  Img.Symbols.back().Name = "__imp__other_TerminateProcess@8";
  const auto Decorated = Source();
  EXPECT_NE(Decorated.find("__asm__(\"__imp__other_TerminateProcess@8\")"),
            NotFound)
      << Decorated;

  Img.Symbols.back().Name = "__imp__TerminateProcess@8";
  Img.Symbols.back().Addr = 0x3000;
  const auto Conflict = Source();
  EXPECT_EQ(Conflict.find("(*_imp__TerminateProcess)("), NotFound) << Conflict;
  EXPECT_EQ(Conflict.find("__imp__TerminateProcess@8"), NotFound) << Conflict;
}

TEST(CSymbolNames, Win32HeaderImportUsesItsPhysicalStdcallSlots) {
  class HeaderDebug : public NullDebugContext {
  public:
    FunctionSym Declaration;
    std::optional<FunctionSym>
    resolvePrototypeABI(llvm::StringRef Name) const override {
      if (Name == Declaration.Name)
        return Declaration;
      return std::nullopt;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  auto &Decl = Debug.Declaration;
  Decl.Name = "FromHeader";
  Decl.ReturnType = NdType::makeInt(4);
  Decl.Params = {{"number", NdType::makeInt(8)}, {"flags", NdType::makeInt(1)}};
  Decl.PrototypeFromHeader = true;
  Decl.CallConv = DebugCallConv::Stdcall;
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Format = BinaryFormat::COFF;
  Import Imp;
  Imp.Module = "example.dll";
  Imp.Name = Decl.Name;
  Imp.IATAddr = 0x2000;
  Img.Imports.push_back(Imp);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  const auto Source = [&]() {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    auto Thunk = slotThunk("_FromHeader", Imp.Name.c_str(), Img.Arch);
    EXPECT_TRUE(HighCEmitter().emit({Thunk}, OS, Options, &Debug));
    return Text;
  };
  const auto First = Source();
  EXPECT_NE(First.find("__asm__(\"__imp__FromHeader@12\")"), NotFound) << First;
  std::swap(Decl.Params.front(), Decl.Params.back());
  const auto Last = Source();
  EXPECT_NE(Last.find("__asm__(\"__imp__FromHeader@12\")"), NotFound) << Last;
  Decl.IsVariadic = true;
  EXPECT_EQ(Source().find("__imp__FromHeader@"), NotFound);
  Decl.IsVariadic = false;
  Decl.CallConv = DebugCallConv::Unknown;
  EXPECT_EQ(Source().find("__imp__FromHeader@"), NotFound);
  Decl.CallConv = DebugCallConv::Stdcall;
  Decl.Params.back().second.reset();
  EXPECT_EQ(Source().find("__imp__FromHeader@"), NotFound);
}

TEST(CSymbolNames, AWrapperNamedLikeItsImportCallsTheSlotTheImageNames) {
  // MinGW's own `__getmainargs` (0x1000) calls msvcrt's through a stub
  // (0x3000) whose slot the linker named `__imp____msvcrt_getmainargs`, after
  // the section symbol there; its `__imp____getmainargs` (0x4000) points to
  // the wrapper itself.  Neither that variable nor a label to
  // `___getmainargs` names the callee.
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Format = BinaryFormat::COFF;
  Segment Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 0x2100;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(0x2100, 0xC3);
  Img.Segments.push_back(std::move(Text));
  Import Imp;
  Imp.Module = "msvcrt.dll";
  Imp.Name = "__getmainargs";
  Imp.IATAddr = 0x5000;
  Img.Imports.push_back(std::move(Imp));
  ASSERT_TRUE(Img.recordImportStub(0x3000, 0));
  for (const auto &[Name, Addr] :
       {std::pair<const char *, va_t>{".idata$5", 0x5000},
        {"__imp____msvcrt_getmainargs", 0x5000},
        {"__imp____getmainargs", 0x4000}}) {
    Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Addr;
    Img.Symbols.push_back(std::move(Sym));
  }
  HighFunc Wrapper = slotThunk("___getmainargs", "__getmainargs", Arch::X86);
  Wrapper.Body.front().RetVal->CallAddr = 0x3000;
  const std::string Source =
      emitFor({Wrapper}, BinaryFormat::COFF, Arch::X86, &Img);
  EXPECT_NE(Source.find("(*_imp____msvcrt_getmainargs)("), NotFound) << Source;
  EXPECT_NE(Source.find("return _imp____msvcrt_getmainargs("), NotFound)
      << Source;
  EXPECT_EQ(Source.find("_imp____getmainargs"), NotFound) << Source;
  EXPECT_EQ(Source.find("__asm__(\"___getmainargs\")"), NotFound) << Source;

  // Without the slot's own symbol, `__imp____getmainargs` is the wrapper's
  // pointer and no name for the slot: the callee keeps its own identifier.
  llvm::erase_if(Img.Symbols, [](const Symbol &Sym) {
    return Sym.Name == "__imp____msvcrt_getmainargs";
  });
  const std::string Unnamed =
      emitFor({Wrapper}, BinaryFormat::COFF, Arch::X86, &Img);
  EXPECT_EQ(Unnamed.find("_imp____getmainargs"), NotFound) << Unnamed;
  EXPECT_EQ(Unnamed.find("__asm__(\"___getmainargs\")"), NotFound) << Unnamed;
  EXPECT_NE(Unnamed.find("return __getmainargs_3000("), NotFound) << Unnamed;
}

TEST(CSymbolNames, ACallToAVariadicImportsStubKeepsItsArguments) {
  // MinGW's `fprintf: jmp [__imp_fprintf]` has no C signature that passes
  // `...` on, so it is defined without parameters; report(f, fmt, n) calls
  // it through the slot it jumps through and passes all three.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  Segment Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 0x200;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(0x200, 0xC3);
  Img.Segments.push_back(std::move(Text));
  Import Imp;
  Imp.Module = "msvcrt.dll";
  Imp.Name = "fprintf";
  Imp.IATAddr = 0x3000;
  Img.Imports.push_back(std::move(Imp));
  ASSERT_TRUE(Img.recordImportStub(0x1000, 0));
  std::vector<ExprPtr> Arguments;
  for (int I = 0; I < 3; ++I) {
    MedVar Var;
    Var.Kind = MedVar::Param;
    Var.Id = I;
    Var.Size = 8;
    Var.TheArch = Arch::X64;
    Arguments.push_back(HighExpr::makeVar(Var, NdType::makeInt(8)));
  }
  HighFunc Report =
      function("report", 0x1100, {callStatement("fprintf", 0x1000, Arguments)});
  Report.Params = {{"arg0", NdType::makeInt(8)},
                   {"arg1", NdType::makeInt(8)},
                   {"arg2", NdType::makeInt(8)}};
  const std::string Source = emitFor(
      {function("fprintf", 0x1000, {callStatement("fprintf", 0x3000)}), Report},
      BinaryFormat::COFF, Arch::X64, &Img);
  const size_t Body = Source.find(" report(");
  ASSERT_NE(Body, NotFound) << Source;
  EXPECT_NE(Source.find("__imp_fprintf((void *)(uintptr_t)arg0, "
                        "(void *)(uintptr_t)arg1, arg2)",
                        Body),
            NotFound)
      << Source;
}

TEST(CSymbolNames, ObjectsReadByTheirPathsWithTheirSymbolsBeside) {
  constexpr va_t Text = 0x1000, Data = 0x4000;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Segment Code;
  Code.Name = ".text";
  Code.VA = Text;
  Code.Data.assign(0x100, 0xC3);
  Code.Size = Code.Data.size();
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Segments.push_back(std::move(Code));
  Segment Values;
  Values.Name = ".data";
  Values.VA = Data;
  Values.Data.assign(0x40, 0);
  Values.Size = Values.Data.size();
  Values.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.Segments.push_back(std::move(Values));
  for (const auto &[Name, Addr] : {std::pair{"_ZTV8QDomNode", Data},
                                   std::pair{"main.Flags", Data + 0x20}}) {
    Symbol Object;
    Object.Name = Name;
    Object.Addr = Addr;
    Object.Size = 8;
    Img.Symbols.push_back(std::move(Object));
  }
  HighFunc Reader = function("reader", Text, {});
  for (va_t Addr : {Data, Data + 0x20}) {
    HighStmt Store;
    Store.Kind = StmtKind::Store;
    Store.StoreAddr = HighExpr::makeConst(Addr, 8);
    Store.StoreVal = HighExpr::makeConst(1, 8);
    Store.StoreVal->Type = NdType::makeInt(8, false);
    Reader.Body.insert(Reader.Body.begin(), std::move(Store));
  }
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Reader}, OS, Options));
  EXPECT_NE(Source.find("/* neverd.image: 0x4000 vtable for QDomNode */\n"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("QDomNode_vtable = 1;"), NotFound) << Source;
  EXPECT_NE(Source.find("/* neverd.image: 0x4020 main.Flags */\n"), NotFound)
      << Source;
  EXPECT_NE(Source.find("main_Flags = 1;"), NotFound) << Source;
}

TEST(CSymbolNames, OtherLanguageLabelsLinkToTheirSymbols) {
#if !defined(__linux__)
  GTEST_SKIP() << "links an ELF program on the host";
#else
  if (llvm::StringRef(NEVERD_RUNTIME_FIXTURE_COMPILER).empty())
    GTEST_SKIP() << "needs a GNU-style host C compiler";
  // The stubs define each callee under its symbol, as Go, Rust and
  // Objective-C objects would; the emitted C must reach each one through its
  // label.
  const std::string Stubs = R"(
#include <stdint.h>
unsigned called;
int64_t main_main(void);
#define DEFINE(Stub, Symbol, Bit)                                              \
  void Stub(void) __asm__(Symbol);                                             \
  void Stub(void) { called |= Bit; }
DEFINE(drop_string, "_RINvNtCs4NRVxsYgnAr_4core3ptr9drop_glueNtNtCscdodAO9FK5_"
                    "5alloc6string6StringECs8vGhbR5OvgK_13rust_eh_probe", 1)
DEFINE(drop_vec, "_RINvNtCs4NRVxsYgnAr_4core3ptr9drop_glueNtNtCscdodAO9FK5_"
                 "5alloc3vec3VecECs8vGhbR5OvgK_13rust_eh_probe", 2)
DEFINE(do_printf, "fmt.(*pp).doPrintf", 4)
DEFINE(length, "-[NSString length]", 8)
DEFINE(clone, "foo.constprop.0", 16)
DEFINE(cxx_foo, "_Z3foov", 32)
DEFINE(c_foo, "foo", 64)
DEFINE(keyword, "int", 128)
DEFINE(predefined, "__func__", 256)
int main(void) { main_main(); return called == 511 ? 0 : 1; }
)";
  const std::string Source =
      emitHighC(otherLanguageCaller(), BinaryFormat::ELF, Arch::X64);
  llvm::SmallString<128> SourcePath, StubPath, BinaryPath;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-other-names", "c",
                                                  SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-other-names-stubs",
                                                  "c", StubPath));
  llvm::FileRemover RemoveStubs(StubPath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-other-names", "exe",
                                                  BinaryPath));
  llvm::FileRemover RemoveBinary(BinaryPath);
  for (const auto &[Path, Text] : {std::pair{SourcePath.str(), Source},
                                   std::pair{StubPath.str(), Stubs}}) {
    std::error_code Error;
    llvm::raw_fd_ostream Out(Path, Error);
    ASSERT_FALSE(Error) << Error.message();
    Out << Text;
  }
  std::string Message;
  const int Compiled =
      llvm::sys::ExecuteAndWait(NEVERD_RUNTIME_FIXTURE_COMPILER,
                                {NEVERD_RUNTIME_FIXTURE_COMPILER, "-std=c11",
                                 "-w", SourcePath, StubPath, "-o", BinaryPath},
                                std::nullopt, {}, 60, 0, &Message);
  ASSERT_EQ(Compiled, 0) << Message << '\n' << Source;
  EXPECT_EQ(llvm::sys::ExecuteAndWait(BinaryPath, {BinaryPath}, std::nullopt,
                                      {}, 30, 0, &Message),
            0)
      << Message << '\n'
      << Source;
#endif
}

/// Clang's assembly for \p Source on \p Triple, or an error.
llvm::Expected<std::string> assemblyForTarget(const std::string &Source,
                                              llvm::StringRef Triple) {
  const std::string Compiler = NEVERD_TEST_CLANG;
  llvm::SmallString<128> SourcePath, AsmPath;
  if (llvm::sys::fs::createTemporaryFile("neverd-target-names", "c",
                                         SourcePath) ||
      llvm::sys::fs::createTemporaryFile("neverd-target-names", "s", AsmPath))
    return llvm::createStringError("cannot create temporary files");
  llvm::FileRemover RemoveSource(SourcePath);
  llvm::FileRemover RemoveAsm(AsmPath);
  {
    std::error_code Error;
    llvm::raw_fd_ostream Out(SourcePath, Error);
    if (Error)
      return llvm::createStringError(Error.message());
    Out << Source;
  }
  const std::string Target = ("--target=" + Triple).str();
  std::string Message;
  if (llvm::sys::ExecuteAndWait(Compiler,
                                {Compiler, "-std=gnu17", Target,
                                 "-ffreestanding", "-w", "-S", SourcePath, "-o",
                                 AsmPath},
                                std::nullopt, {}, 60, 0, &Message) != 0)
    return llvm::createStringError("clang failed: " + Message);
  auto Assembly = llvm::MemoryBuffer::getFile(AsmPath);
  if (!Assembly)
    return llvm::createStringError(Assembly.getError().message());
  return (*Assembly)->getBuffer().str();
}

TEST(CSymbolNames, LLVMCDistinguishesImageCalleesByEntry) {
  // Only one file's static helper is in the unit. Calling another file's
  // two-argument helper by a numbered C name but the first one's assembler
  // label would still bind the call to the one-argument definition.
  for (Arch Target : {Arch::X86, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(Target));
    BinaryImage Image = startupImage();
    Image.Arch = Target;
    Image.Bits = Target == Arch::X86 ? Bitness::Bits32 : Bitness::Bits64;
    for (auto &Sym : Image.Symbols)
      Sym.Name = "helper";
    Import Imported;
    Imported.Name = "read_item";
    Imported.IATAddr = 0x3000;
    Image.Imports.push_back(std::move(Imported));
    ASSERT_TRUE(Image.recordImportStub(0x1190, 0));
    CEmitterOptions Options;
    Options.TheArch = Target;
    Options.Format = Image.Format;
    Options.Image = &Image;
    for (bool DeclarationFirst : {false, true}) {
      SCOPED_TRACE(DeclarationFirst);
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Diagnostic;
      const std::string Body = "define i32 @helper(i32 %x) { ret i32 %x }\n";
      const std::string Decl = "declare i32 @sub_1180(i32, i32)\n";
      const std::string IR =
          (DeclarationFirst ? Decl + Body : Body + Decl) + R"(
declare i32 @same_entry(i32)
declare i32 @sub_1190(i32)
define i32 @caller() {
  %a = call i32 @same_entry(i32 5)
  %b = call i32 @sub_1180(i32 7, i32 3)
  %c = call i32 @sub_1190(i32 %a)
  %r = add i32 %c, %b
  ret i32 %r
}
)";
      auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
      ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
      rewrite_source::setOriginalVA(*Module->getFunction("helper"), 0x1150);
      rewrite_source::setOriginalVA(*Module->getFunction("same_entry"), 0x1150);
      if (DeclarationFirst) {
        auto *Callee = Module->getFunction("sub_1180");
        Callee->setName("other_helper");
        rewrite_source::setOriginalVA(*Callee, 0x1180);
      }
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Image));
      EXPECT_NE(Source.find("helper_1180(uint32_t, uint32_t);"), NotFound)
          << Source;
      EXPECT_NE(Source.find("helper_1180(7, 3)"), NotFound) << Source;
      EXPECT_NE(Source.find("helper_2(uint32_t) __asm__(\"helper\");"),
                NotFound)
          << Source;
      EXPECT_NE(Source.find("helper_2(5)"), NotFound) << Source;
      EXPECT_NE(Source.find("read_item(uint32_t);"), NotFound) << Source;
      if (DeclarationFirst)
        continue;
      if (!llvm::StringRef(NEVERD_TEST_CLANG).empty()) {
        auto Assembly =
            assemblyForTarget(Source, Target == Arch::X86 ? "i386-linux-gnu"
                                                          : "x86_64-linux-gnu");
        ASSERT_TRUE(static_cast<bool>(Assembly))
            << llvm::toString(Assembly.takeError()) << Source;
        EXPECT_NE(Assembly->find("helper_1180"), NotFound) << *Assembly;
      }

      // With both bodies omitted the shared label identifies neither target.
      Module->getFunction("helper")->eraseFromParent();
      std::string Omitted;
      llvm::raw_string_ostream OtherOS(Omitted);
      ASSERT_TRUE(
          LLVMCEmitter().emit(*Module, OtherOS, Options, nullptr, &Image));
      EXPECT_NE(Omitted.find("helper_1150(5)"), NotFound) << Omitted;
      EXPECT_NE(Omitted.find("helper_1180(7, 3)"), NotFound) << Omitted;
      EXPECT_EQ(Omitted.find("__asm__(\"helper\")"), NotFound) << Omitted;
    }
  }
}

TEST(CSymbolNames, MicrosoftImportsLinkByTheirDecoratedNames) {
  if (llvm::StringRef(NEVERD_TEST_CLANG).empty())
    GTEST_SKIP() << "needs clang";
  // A member function no MSVC rule describes, on 64-bit and 32-bit Windows.
  // 32-bit Windows decorates C names with an underscore, never C++ names.
  for (const auto &[Target, Triple, Symbol] :
       {std::tuple{Arch::X64, "x86_64-pc-windows-msvc",
                   "?Get@MemManager@Contoso@@QEAAPEAXXZ"},
        std::tuple{Arch::X86, "i686-pc-windows-msvc",
                   "?Get@MemManager@Contoso@@QAEPAXXZ"}}) {
    SCOPED_TRACE(Triple);
    const std::string Source =
        emitHighC({function("caller", 0x1000, {callStatement(Symbol, 0x2000)})},
                  BinaryFormat::COFF, Target);
    EXPECT_NE(Source.find("Contoso_MemManager_Get();"), NotFound) << Source;
    EXPECT_NE(Source.find((llvm::Twine("__asm__(\"") + Symbol + "\")").str()),
              NotFound)
        << Source;
    EXPECT_NE(Source.find("Contoso::MemManager::Get(void)"), NotFound)
        << Source;
    auto Assembly = assemblyForTarget(Source, Triple);
    ASSERT_TRUE(static_cast<bool>(Assembly))
        << llvm::toString(Assembly.takeError()) << Source;
    EXPECT_NE(Assembly->find((llvm::Twine("\"") + Symbol + "\"").str()),
              NotFound)
        << *Assembly;
    EXPECT_EQ(Assembly->find("_?Get"), NotFound) << *Assembly;
  }
}

TEST(CSymbolNames, AStubOfALibraryDeclaredRoutineCallsTheRoutine) {
  // glibc's headers declare __isoc23_sscanf, which no C library table lists:
  // the image's PLT stub to it steps aside from the routine's name by that
  // declaration, so a call to the stub is a call to the routine, with every
  // argument it passes, and the unit declares the routine itself.  Called
  // as the stub, the call kept the stub's own two parameters.
  class LibraryDebug : public NullDebugContext {
  public:
    explicit LibraryDebug(std::string Name) : Name(std::move(Name)) {}
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      return Address == 0x1000 ? std::optional(declaration(Address))
                               : std::nullopt;
    }
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Routine) const override {
      return Routine == Name ? std::optional(declaration(0)) : std::nullopt;
    }
    bool hasInfo() const override { return true; }

  private:
    std::string Name;
    FunctionSym declaration(va_t Address) const {
      FunctionSym F;
      F.Name = Name;
      F.Addr = Address;
      F.ReturnType = NdType::makeInt(4);
      const auto Text = NdType::makePtr(NdType::makeInt(1));
      F.Params = {{"__s", Text}, {"__format", Text}};
      F.IsVariadic = true;
      F.PrototypeFromCLibrary = true;
      return F;
    }
  };
  const auto Emit = [](const std::string &Routine, BinaryFormat Format,
                       const std::string &Symbol) {
    LibraryDebug Debug(Routine);
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Format = Format;
    Segment Text;
    Text.Name = ".text";
    Text.VA = 0x1000;
    Text.Size = 0x300;
    Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Text.Data.assign(0x300, 0xC3);
    Img.Segments.push_back(std::move(Text));
    Import Imp;
    Imp.Name = Symbol;
    Imp.IATAddr = 0x4000;
    Img.Imports.push_back(std::move(Imp));
    EXPECT_TRUE(Img.recordImportStub(0x1000, 0));
    std::vector<ExprPtr> Arguments;
    for (uint64_t I = 1; I <= 5; ++I)
      Arguments.push_back(HighExpr::makeConst(I, 8));
    const std::vector<HighFunc> Funcs = {
        function(Routine.c_str(), 0x1000, {}),
        function("caller", 0x1200,
                 {callStatement(Routine.c_str(), 0x1000, Arguments)})};
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = Format;
    Options.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    EXPECT_TRUE(HighCEmitter().emit(Funcs, OS, Options, &Debug));
    OS.flush();
    return Source;
  };
  const std::string Source =
      Emit("__isoc23_sscanf", BinaryFormat::ELF, "__isoc23_sscanf");
  const size_t Caller = Source.find(" caller(");
  ASSERT_NE(Caller, NotFound) << Source;
  const size_t Call = Source.find("    __isoc23_sscanf(", Caller);
  ASSERT_NE(Call, NotFound) << Source;
  const std::string Line = Source.substr(Call, Source.find('\n', Call) - Call);
  EXPECT_EQ(std::count(Line.begin(), Line.end(), ','), 4) << Source;
  EXPECT_NE(Line.find("5)"), NotFound) << Source;
  const size_t Declared = Source.find("__isoc23_sscanf(");
  ASSERT_NE(Declared, NotFound) << Source;
  EXPECT_LT(Declared, Caller) << Source;
}

TEST(CSymbolNames, EachCallOfAStubNamesTheCalleeItsArgumentsFit) {
  // A call of a stub to a variadic routine its headers declare calls the
  // routine when it passes the routine's fixed arguments, and the stub when
  // it passes fewer. Two calls of one stub in one definition differ only in
  // that count; the writer answers each call's identifier once, and its
  // answer to the first must not name the second's callee.
  class LibraryDebug : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      return Address == 0x1000 ? std::optional(declaration(Address))
                               : std::nullopt;
    }
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Routine) const override {
      return Routine == "__isoc23_sscanf" ? std::optional(declaration(0))
                                          : std::nullopt;
    }
    bool hasInfo() const override { return true; }

  private:
    static FunctionSym declaration(va_t Address) {
      FunctionSym F;
      F.Name = "__isoc23_sscanf";
      F.Addr = Address;
      F.ReturnType = NdType::makeInt(4);
      const auto Text = NdType::makePtr(NdType::makeInt(1));
      F.Params = {{"__s", Text}, {"__format", Text}};
      F.IsVariadic = true;
      F.PrototypeFromCLibrary = true;
      return F;
    }
  };
  LibraryDebug Debug;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::ELF;
  Segment Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 0x300;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(0x300, 0xC3);
  Img.Segments.push_back(std::move(Text));
  Import Imp;
  Imp.Name = "__isoc23_sscanf";
  Imp.IATAddr = 0x4000;
  Img.Imports.push_back(std::move(Imp));
  ASSERT_TRUE(Img.recordImportStub(0x1000, 0));
  const auto Arguments = [](unsigned Count) {
    std::vector<ExprPtr> Values;
    for (uint64_t I = 1; I <= Count; ++I)
      Values.push_back(HighExpr::makeConst(I, 8));
    return Values;
  };
  for (const bool FullFirst : {true, false}) {
    std::vector<HighStmt> Calls = {
        callStatement("__isoc23_sscanf", 0x1000, Arguments(3)),
        callStatement("__isoc23_sscanf", 0x1000, Arguments(1))};
    if (!FullFirst)
      std::swap(Calls[0], Calls[1]);
    const std::vector<HighFunc> Funcs = {
        function("__isoc23_sscanf", 0x1000, {}),
        function("caller", 0x1200, std::move(Calls))};
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit(Funcs, OS, Options, &Debug));
    OS.flush();
    const size_t Caller = Source.find(" caller(");
    ASSERT_NE(Caller, NotFound) << Source;
    const std::string Body = Source.substr(Caller);
    // The stub's own identifier steps aside from the routine's name.
    const size_t Routine = Body.find("    __isoc23_sscanf(");
    const size_t Stub = Body.find("    __isoc23_sscanf_");
    ASSERT_NE(Routine, NotFound) << Source;
    ASSERT_NE(Stub, NotFound) << Source;
    EXPECT_EQ(Routine < Stub, FullFirst) << Source;
    const auto CallLine = [&](size_t At) {
      return Body.substr(At, Body.find('\n', At) - At);
    };
    const std::string Full = CallLine(Routine);
    EXPECT_EQ(std::count(Full.begin(), Full.end(), ','), 2) << Source;
    EXPECT_NE(Full.find("3)"), NotFound) << Source;
  }
}

TEST(CSymbolNames, ACloneStubPassesItsThreadArgumentsOn) {
  // A stub that jumps to clone passes on its four fixed arguments and the
  // thread-id pointers and TLS descriptor clone reads after them; its
  // function parameter is declared as a function pointer names one.
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  c_stub::writeVariadicImportStub(
      OS, "clone_stub", "clone", {}, libc::libcVariadicForward("clone"),
      libc::LibCVariant::GNU, Arch::X64, BinaryFormat::ELF);
  OS.flush();
  EXPECT_NE(Text.find("extern int clone(int (*)(void *), void *, int, void "
                      "*, ...);"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("int clone_stub(int (*arg0)(void *), void *arg1, int "
                      "arg2, void *arg3, ...) {"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("return clone(arg0, arg1, arg2, arg3, argument4, "
                      "argument5, argument6);"),
            std::string::npos)
      << Text;
}

TEST(CSymbolNames, AStubPassesItsListAsTheWordATabledFormTakes) {
  // glibc's fortified __fprintf_chk stub hands its arguments to
  // __vfprintf_chk, which no header the unit includes declares: the unit
  // declares it from the runtime's table, which takes the list as the
  // machine word a call passes, as the program's own calls of it do.  The
  // stub declares it the same, once: `va_list` beside `void *` conflicted.
  const libc::LibCVariadicForward *Forward =
      libc::libcVariadicForward("__fprintf_chk");
  ASSERT_NE(Forward, nullptr);
  for (const auto &[TheArch, Word] : {std::pair{Arch::X64, "arguments)"},
                                      {Arch::AArch64, "(void *)&arguments)"},
                                      {Arch::ARM, "*(void **)&arguments)"}}) {
    SCOPED_TRACE(static_cast<int>(TheArch));
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    c_stub::writeVariadicImportStub(OS, "fprintf_chk_stub", "__fprintf_chk", {},
                                    Forward, libc::LibCVariant::GNU, TheArch,
                                    BinaryFormat::ELF);
    OS.flush();
    EXPECT_EQ(Text.find("va_list);"), std::string::npos) << Text;
    EXPECT_NE(Text.find("const char *, void *);"), std::string::npos) << Text;
    EXPECT_NE(
        Text.find("__vfprintf_chk(arg0, arg1, format, " + std::string(Word)),
        std::string::npos)
        << Text;
  }
  // A form a header declares keeps the header's va_list.
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  c_stub::writeVariadicImportStub(
      OS, "fprintf_stub", "fprintf", {}, libc::libcVariadicForward("fprintf"),
      libc::LibCVariant::GNU, Arch::X64, BinaryFormat::ELF);
  OS.flush();
  EXPECT_NE(Text.find("extern int vfprintf(FILE *, const char *, va_list);"),
            std::string::npos)
      << Text;
}

} // namespace

TEST(CSymbolNames, CopiesOfHeaderRoutinesStepAsideFromTheirNames) {
  // A PLT stub named like the C library routine it jumps to, a C++ function
  // whose identifier would be one (`sigaddset(unsigned long*, int)`), and a
  // copy the image defines are not the routines <string.h> and <signal.h>
  // declare: their definitions take their addresses, as LLVM-C's do, and a
  // call to the stub reaches the routine by its own name.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::ELF;
  Segment Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 0x300;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(0x300, 0xC3);
  Img.Segments.push_back(std::move(Text));
  Import Imp;
  Imp.Name = "strlen";
  Imp.IATAddr = 0x4000;
  Img.Imports.push_back(std::move(Imp));
  ASSERT_TRUE(Img.recordImportStub(0x1000, 0));
  std::vector<HighFunc> Funcs = {
      function("strlen", 0x1000, {}), function("_Z9sigaddsetPmi", 0x1100, {}),
      function("caller", 0x1200,
               {callStatement("strlen", 0x1000, {HighExpr::makeConst(0, 8)}),
                callStatement(
                    "_Z9sigaddsetPmi", 0x1100,
                    {HighExpr::makeConst(0, 8), HighExpr::makeConst(2, 4)})})};
  const std::string Source = emitFor(Funcs, BinaryFormat::ELF, Arch::X64, &Img);
  EXPECT_NE(Source.find("strlen_1000("), std::string::npos) << Source;
  EXPECT_NE(Source.find("sigaddset_1100("), std::string::npos) << Source;
  EXPECT_NE(Source.find("    strlen("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("strlen_1000(0"), std::string::npos) << Source;
  EXPECT_NE(Source.find("    sigaddset_1100("), std::string::npos) << Source;
}

TEST(CSymbolNames, AnOmittedWin64PrintfSharesTheInlineHeadersPrototype) {
  // The other call brings the UCRT's inline printf into the same unit.
  // With an open alias Clang rewrites printf(format, value) to printf(format)
  // when it materializes that definition, even at -O1.
  BinaryImage Image = startupImage();
  Image.Format = BinaryFormat::COFF;
  Image.Symbols.back().Name = "printf";
  const HighFunc Caller = function(
      "report", 0x1000,
      {callStatement("puts", 0x2000, {HighExpr::makeConst(0, 8)}),
       callStatement("printf", 0x1180,
                     {HighExpr::makeConst(0, 8), HighExpr::makeConst(42, 4)})});
  const std::string Source =
      emitFor({Caller}, BinaryFormat::COFF, Arch::X64, &Image);
  EXPECT_NE(Source.find("#include <stdio.h>"), NotFound) << Source;
  EXPECT_NE(Source.find("extern __typeof__(printf) printf_1180 "
                        "__asm__(\"printf\");"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("printf_1180((uint64_t)0, 0x2A)"), NotFound) << Source;
}

TEST(CSymbolNames, OmittedImageHeaderRoutinesKeepTheirRecoveredDeclarations) {
  // A selected caller still references the image's own routine. Omitting the
  // callee's body must not replace its recovered interface with a host header
  // declaration, or redeclare that header's ordinary identifier incompatibly.
  class ImageDebug : public NullDebugContext {
  public:
    std::string Name;
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x1180)
        return std::nullopt;
      FunctionSym F;
      F.Name = Name;
      F.Addr = Address;
      F.ReturnType = NdType::makeInt(8, false);
      F.Params = {{"first", F.ReturnType},
                  {"second", F.ReturnType},
                  {"third", F.ReturnType}};
      return F;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  for (const auto &[Name, Listed] :
       std::initializer_list<std::pair<const char *, bool>>{
           {"strlen", true},
           {"qsort", true},
           {"wcschr", true},
           {"_strupr", true},
           {"wcscpy_s", true},
           {"_wcsicmp", false}}) {
    SCOPED_TRACE(Name);
    Debug.Name = Name;
    BinaryImage Image = startupImage();
    Image.Format = BinaryFormat::COFF;
    if (Listed)
      Image.Symbols.back().Name = Name;
    else
      Image.Symbols.pop_back(); // Only debug info names the omitted target.
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    Options.Image = &Image;
    const auto Caller =
        returnsCall("caller", 0x1000,
                    HighExpr::makeCall(Name, 0x1180,
                                       {HighExpr::makeConst(1, 8),
                                        HighExpr::makeConst(2, 8),
                                        HighExpr::makeConst(3, 8)}));
    std::string High;
    llvm::raw_string_ostream HighOS(High);
    ASSERT_TRUE(HighCEmitter().emit({Caller}, HighOS, Options, &Debug));

    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(R"(
declare i64 @sub_1180(i64, i64, i64)
define i64 @caller() {
  %result = call i64 @sub_1180(i64 1, i64 2, i64 3)
  ret i64 %result
}
)",
                                            Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    std::string LLVM;
    llvm::raw_string_ostream LLVMOS(LLVM);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, LLVMOS, Options, &Debug, &Image));
    auto *Callee = Module->getFunction("sub_1180");
    ASSERT_NE(Callee, nullptr);
    Callee->setName(Name);
    rewrite_source::setOriginalVA(*Callee, 0x1180);
    std::string NamedLLVM;
    llvm::raw_string_ostream NamedOS(NamedLLVM);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, NamedOS, Options, &Debug, &Image));
    for (const auto &Source : {High, LLVM, NamedLLVM}) {
      EXPECT_NE(Source.find(std::string(Name) + "_1180("), NotFound) << Source;
      EXPECT_NE(Source.find("__asm__(\"" + std::string(Name) + "\")"), NotFound)
          << Source;
      EXPECT_NE(Source.find("_1180(1, 2, 3)"), NotFound) << Source;
      for (const char *Optimization : {"-O0", "-O2"})
        source_call_execution_test::checkSyntax(
            "#include <stdlib.h>\n#include <string.h>\n#include <wchar.h>\n" +
                Source,
            {Optimization, "-Werror=int-conversion",
             "-Werror=incompatible-pointer-types"});
    }
  }
}

/// An executable image whose text holds `caller` at 0x1000 and \p Symbol at
/// 0x1100.
static BinaryImage imageWith(const char *Symbol) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Segment Text;
  Text.Name = ".text";
  Text.VA = 0x1000;
  Text.Size = 0x200;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(0x200, 0xC3);
  Img.Segments.push_back(std::move(Text));
  for (const auto &[Name, Addr] :
       {std::pair<const char *, va_t>{"caller", 0x1000}, {Symbol, 0x1100}}) {
    neverd::Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Addr;
    Sym.IsFunc = true;
    Img.Symbols.push_back(std::move(Sym));
  }
  return Img;
}

// Clang lowers a 64-bit remainder to a call to __umoddi3 on i386. A
// translated local copy that still has that linker name can call itself
// instead of the compiler's runtime, even at -O0.
TEST(CSymbolNames, APrivateDoubleWordRoutineLeavesTheCompilerItsName) {
  BinaryImage Image = imageWith("__umoddi3");
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  const auto Word = NdType::makeInt(4, false);
  auto Local = function("__umoddi3", 0x1100, {});
  Local.Params = {{"low", Word}, {"high", Word}, {"d", Word}, {"upper", Word}};
  const auto Caller =
      returnsCall("caller", 0x1000,
                  HighExpr::makeCall(
                      "__umoddi3", 0x1100,
                      {HighExpr::makeConst(19, 4), HighExpr::makeConst(0, 4),
                       HighExpr::makeConst(7, 4), HighExpr::makeConst(0, 4)}));
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
define i64 @__umoddi3(i32 %low, i32 %high, i32 %d, i32 %upper) {
  ret i64 0
}
define i64 @caller() {
  %value = call i64 @__umoddi3(i32 19, i32 0, i32 7, i32 0)
  ret i64 %value
}
)",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  auto *Helper = Module->getFunction("__umoddi3");
  ASSERT_NE(Helper, nullptr);
  rewrite_source::setOriginalVA(*Helper, 0x1100);
  const auto Check = [&](bool Private) {
    std::string High, LLVM;
    llvm::raw_string_ostream HighOS(High), LLVMOS(LLVM);
    const bool Selected = !Options.WholeProgram;
    std::vector<HighFunc> Funcs{Caller};
    if (!Selected)
      Funcs.push_back(Local);
    ASSERT_TRUE(HighCEmitter().emit(Funcs, HighOS, Options));
    // LLVMC selects a single function by pointer. Its full-module API
    // can leave the HighC option at its default.
    auto LLVMOptions = Options;
    LLVMOptions.WholeProgram = false;
    ASSERT_TRUE(LLVMCEmitter().emit(
        *Module, LLVMOS, LLVMOptions, nullptr, &Image,
        Selected ? Module->getFunction("caller") : nullptr));
    for (const auto &Source : {High, LLVM}) {
      const char *Expected = Private ? "__umoddi3_1100(" : "__umoddi3(";
      const auto First = Source.find(Expected);
      EXPECT_NE(First, NotFound) << Source;
      if (First == NotFound)
        continue;
      EXPECT_NE(Source.find(Expected, First + 1), NotFound) << Source;
      if (Private) {
        EXPECT_EQ(Source.find("__umoddi3("), NotFound) << Source;
        EXPECT_EQ(Source.find("__asm__(\"__umoddi3\")"), NotFound) << Source;
      }
    }
  };
  Check(false);
  Options.WholeProgram = true;
  Check(true);
  Image.IsRelocatable = true;
  Check(false);
  Image.IsRelocatable = false;
  Export Public;
  Public.Name = "__umoddi3";
  Public.Addr = 0x1100;
  Image.Exports.push_back(Public);
  Check(false);
  Image.Exports.front().StaticOnly = true;
  Check(true);
  Image.Arch = Options.TheArch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Check(false);
}

TEST(CSymbolNames, DarwinOptionalArgumentStubsRequireTheExactImport) {
  for (const Arch Target : {Arch::AArch64, Arch::X64})
    for (const char *Name : {"open", "fcntl"}) {
      SCOPED_TRACE(Name);
      BinaryImage Image = imageWith("_consumer");
      Image.Format = BinaryFormat::MachO;
      Image.Arch = Target;
      Import External;
      External.Name = std::string("_") + Name;
      Image.Imports.push_back(External);
      ASSERT_TRUE(Image.recordImportStub(0x1100, 0));
      const auto *Forward = libc::libcVariadicForward(Name);
      ASSERT_NE(Forward, nullptr);
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      const auto Write = [&](va_t Entry) {
        c_stub::writeVariadicImportStub(Out, "fixture_stub", Name, {}, Forward,
                                        libc::LibCVariant::Darwin, Target,
                                        Image.Format, &Image, Entry);
      };
      Write(0x1100);
      const std::string Branch = Target == Arch::X64 ? "jmp " : "b ";
      EXPECT_NE(Source.find("__attribute__((naked))"), NotFound) << Source;
      EXPECT_NE(Source.find("__asm__(\"" + Branch + External.Name + "\")"),
                NotFound)
          << Source;
      EXPECT_EQ(Source.find("va_arg"), NotFound) << Source;
      EXPECT_THROW(Write(0x1000), std::invalid_argument);
      Image.Imports.front().Name = "_other";
      EXPECT_THROW(Write(0x1100), std::invalid_argument);
    }
}

TEST(CSymbolNames, SelectedRustUnitsShareStorageAndBindVtableEntries) {
  // Each selected unit of a Mach-O or COFF image names the one original
  // storage, as LLVM C does: a unit's own copy of the bytes would define a
  // symbol another unit defines too (MinGW's `.refptr.__xc_a`).
  BinaryImage Image = imageWith("_method");
  Image.ExceptionMetadata.Runtime.Runtime = SourceLanguageRuntime::Rust;
  Image.ExceptionMetadata.Runtime.IsMixed = true;
  Image.ExceptionMetadata.Runtime.SecondaryRuntimes.push_back(
      SourceLanguageRuntime::CxxItanium);
  Segment Data;
  Data.VA = 0x2000;
  Data.Size = 64;
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Data.Data.resize(Data.Size);
  Data.Data[9] = 0x11;
  Data.Data[17] = 0x11; // The same bits, without a code relocation.
  Image.Segments.push_back(Data);
  Section Table;
  Table.Name = "__const";
  Table.VA = Data.VA;
  Table.Size = Data.Size;
  Table.Flags = Data.Flags;
  Image.Sections.push_back(Table);
  Image.CodePtrRelocSlots.insert(0x2008);
  for (const auto &[Format, Target] :
       {std::pair{BinaryFormat::MachO, Arch::AArch64},
        std::pair{BinaryFormat::MachO, Arch::X64},
        std::pair{BinaryFormat::COFF, Arch::AArch64},
        std::pair{BinaryFormat::COFF, Arch::X64}}) {
    SCOPED_TRACE(::testing::Message()
                 << unsigned(Format) << ':' << unsigned(Target));
    Image.Format = Format;
    Image.Arch = Target;
    for (const auto &[Name, Entry] :
         {std::pair{"_consumer_one", va_t{0x1000}},
          std::pair{"_consumer_two", va_t{0x1080}}}) {
      CEmitterOptions Opts;
      Opts.TheArch = Image.Arch;
      Opts.Format = Image.Format;
      Opts.Image = &Image;
      Opts.StructuredExceptionSyntax = false;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      // The base and an interior pointer expose the same relocation.
      const auto Func = function(
          Name, Entry,
          {callStatement("_use", 0x3000, {address(0x2000), address(0x2008)})});
      ASSERT_TRUE(HighCEmitter().emit({Func}, Out, Opts));
      EXPECT_NE(Source.find("extern uint8_t unk_1000[4160]"), NotFound)
          << Source;
      EXPECT_NE(Source.find("neverd.image-code: 0x2008=_method */"), NotFound)
          << Source;
      EXPECT_NE(Source.find("&unk_1000[0x1000]"), NotFound) << Source;
      EXPECT_EQ(Source.find("0x2010=_method"), NotFound) << Source;
      EXPECT_EQ(Source.find("uintptr_t w["), NotFound) << Source;
    }
  }
}

TEST(CSymbolNames,
     CallingAndTakingDistinctRustDropInstancesPreservesBothSymbols) {
  constexpr const char *Called = "__ZN4core3ptr42drop_in_place$LT$std..io.."
                                 "error..Error$GT$17h37b0440f3ca79391E";
  constexpr const char *Taken = "__ZN4core3ptr42drop_in_place$LT$alloc..string."
                                ".String$GT$17h44efca77d66461beE";
  BinaryImage Image = imageWith(Called);
  Image.Format = BinaryFormat::MachO;
  Image.Arch = Arch::AArch64;
  Symbol Other = Image.Symbols.back();
  Other.Addr = 0x1120;
  Other.Name = Taken;
  Image.Symbols.push_back(std::move(Other));
  const auto Caller =
      function("_caller", 0x1000,
               {callStatement(Called, 0x1100),
                callStatement("_consume", 0x2000, {address(0x1120)})});
  const std::string Source =
      emitFor({Caller}, BinaryFormat::MachO, Arch::AArch64, &Image);
  EXPECT_NE(Source.find(" core_ptr_drop_in_place() __asm__(\"" +
                        std::string(Called) + "\")"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("neverd_code_core_ptr_drop_in_place_2[] __asm__(\"" +
                        std::string(Taken) + "\")"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("consume(neverd_code_core_ptr_drop_in_place_2);"),
            NotFound)
      << Source;
}

TEST(CSymbolNames, ARustCalleeTheDebugInformationNamesShortLinksByItsSymbol) {
  // DWARF names a Rust function by its last path segment: a call of
  // std::panicking::catch_unwind::cleanup links by the image's symbol for
  // it, not by `cleanup`, which no object defines.
  constexpr const char *Mangled =
      "_ZN3std9panicking12catch_unwind7cleanup17h4cbeba989c115184E";
  class RustDebug : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x1100)
        return std::nullopt;
      FunctionSym F;
      F.Name = "cleanup";
      F.Addr = Address;
      F.ReturnType = NdType::makeInt(8, false);
      F.Params = {{"payload", NdType::makePtr(NdType::makeInt(1, false))}};
      return F;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  const BinaryImage Img = imageWith(Mangled);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  const auto Caller = returnsCall(
      "caller", 0x1000,
      HighExpr::makeCall("sub_1100", 0x1100, {HighExpr::makeConst(0, 8)}));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Caller}, OS, Options, &Debug));
  OS.flush();
  EXPECT_NE(Source.find(" std_panicking_catch_unwind_cleanup(uint8_t* "
                        "payload) __asm__(\"" +
                        std::string(Mangled) + "\");"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("return std_panicking_catch_unwind_cleanup("), NotFound)
      << Source;
  EXPECT_EQ(Source.find(" cleanup("), NotFound) << Source;
}

TEST(CSymbolNames, AUseBeforeTheDefinitionSeesItsSymbol) {
  // The definition of a unit of one function links back by the image's
  // symbol for it, and a use before the definition sees that label first:
  // C takes no label after a function's first use. A Rust vtable among the
  // image's objects takes the address of `write_all_vectored` there, above
  // its definition, and Apple clang rejected the macOS panic=abort fixture's
  // C. Here a call of itself names it before its body.
  constexpr const char *Mangled =
      "_ZN3std2io5Write18write_all_vectored17h489d2ea4db2a469eE";
  const BinaryImage Img = imageWith(Mangled);
  const std::string Source = emitFor(
      {returnsCall(Mangled, 0x1100, HighExpr::makeCall(Mangled, 0x1100, {}))},
      BinaryFormat::ELF, Arch::X64, &Img);
  const std::string Label = "__asm__(\"" + std::string(Mangled) + "\");\n";
  const size_t Defined =
      Source.find(" std_io_Write_write_all_vectored(void) {");
  ASSERT_NE(Defined, NotFound) << Source;
  const size_t First = Source.find(" std_io_Write_write_all_vectored(void)");
  ASSERT_LT(First, Defined) << Source;
  EXPECT_EQ(Source.find(" std_io_Write_write_all_vectored(void) " + Label),
            First)
      << Source;
}

TEST(CSymbolNames, AUnitThatNamesItsDefinitionsKeepsTheirNames) {
  // The Objective-C source projection names each method's C after its
  // implementation's address, the name its callers link by: the image's
  // symbol for the method (`-[Probe run]`) labels no definition there.
  const BinaryImage Img = imageWith("-[Probe run]");
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  Options.LinkDefinitionsByImageSymbol = false;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(HighCEmitter().emit(
      {function("neverd_objc_imp_1100", 0x1100, {})}, OS, Options));
  OS.flush();
  EXPECT_EQ(Text.find("__asm__"), NotFound) << Text;
  EXPECT_NE(Text.find(" neverd_objc_imp_1100(void) {"), NotFound) << Text;
  // Otherwise the unit links back by the image's symbol.
  const std::string Linked =
      emitFor({function("neverd_objc_imp_1100", 0x1100, {})}, BinaryFormat::ELF,
              Arch::X64, &Img);
  EXPECT_NE(Linked.find("__asm__(\""), NotFound) << Linked;
}

TEST(CSymbolNames, ASelectedDefinitionKeepsItsSymbolBesideItsCleanup) {
  constexpr char Drop[] = "core::ptr::drop_in_place<Box<dyn Any> >";
  const BinaryImage Img = imageWith(Drop);
  const std::vector<HighFunc> Unit = {function(Drop, 0x1100, {}),
                                      function("cleanup", 0x1200, {})};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.Image = &Img;
  const std::string Label = "__asm__(\"" + std::string(Drop) + "\")";
  for (const auto &[Selected, Whole] :
       {std::pair{va_t(0x1100), false}, std::pair{va_t(0x1200), false},
        std::pair{InvalidVA, false}, std::pair{va_t(0x1100), true}}) {
    SCOPED_TRACE(Selected);
    SCOPED_TRACE(Whole);
    Options.PrecallEntry = Selected;
    Options.WholeProgram = Whole;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(HighCEmitter().emit(Unit, OS, Options));
    OS.flush();
    EXPECT_EQ(Text.find(Label) != NotFound, Selected == 0x1100 && !Whole)
        << Text;
  }
}

TEST(CSymbolNames, SelectedWin64UnitsKeepSharedCleanupCopiesLocal) {
  const HighFunc Cleanup = function("shared_cleanup", 0x1200, {});
  for (const char *Name : {"first_parent", "second_parent"}) {
    const HighFunc Parent =
        function(Name, 0x1100, {callStatement("shared_cleanup", 0x1200)});
    for (const bool Whole : {false, true}) {
      SCOPED_TRACE(Name);
      SCOPED_TRACE(Whole);
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.Format = BinaryFormat::COFF;
      Options.PrecallEntry = Parent.Entry;
      Options.WholeProgram = Whole;
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      ASSERT_TRUE(HighCEmitter().emit({Parent, Cleanup}, OS, Options));
      OS.flush();
      for (const char *Ending : {";", " {"}) {
        const std::string Local =
            std::string("static uint64_t shared_cleanup(void)") + Ending;
        EXPECT_EQ(Text.find(Local) != NotFound, !Whole) << Text;
      }
      EXPECT_EQ(Text.find(std::string("static uint64_t ") + Name), NotFound)
          << Text;
    }
  }
}

TEST(CSymbolNames, TheCOfOneFunctionDefinesItsSymbol) {
  // A translated function links back into the program by the image's symbol
  // for it where its identifier is another: Rust's drop glue for a crate's
  // own type is a local symbol, which only the C that defines it can supply
  // to the functions that call it. A C function needs no label.
  constexpr const char *Mangled =
      "_ZN4core3ptr35drop_in_place$LT$fixture..Noisy$GT$17h0ef87c32fc1feefdE";
  const BinaryImage Img = imageWith(Mangled);
  const std::string Label = "__asm__(\"" + std::string(Mangled) + "\");\n";
  {
    SCOPED_TRACE("HighC");
    const std::string Glue = emitFor({function(Mangled, 0x1100, {})},
                                     BinaryFormat::ELF, Arch::X64, &Img);
    const size_t Declared = Glue.find(" core_ptr_drop_in_place(void) " + Label);
    ASSERT_NE(Declared, NotFound) << Glue;
    EXPECT_NE(Glue.find(" core_ptr_drop_in_place(void) {", Declared), NotFound)
        << Glue;
    const std::string Plain = emitFor({function("caller", 0x1000, {})},
                                      BinaryFormat::ELF, Arch::X64, &Img);
    EXPECT_EQ(Plain.find("__asm__"), NotFound) << Plain;
    // The image's own strlen keeps out of the C library's name.
    const BinaryImage Library = imageWith("strlen");
    const std::string Copy = emitFor({function("strlen", 0x1100, {})},
                                     BinaryFormat::ELF, Arch::X64, &Library);
    EXPECT_NE(Copy.find(" strlen_1100("), NotFound) << Copy;
    EXPECT_EQ(Copy.find("__asm__(\"strlen\")"), NotFound) << Copy;
  }
  {
    SCOPED_TRACE("LLVM C");
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module =
        llvm::parseAssemblyString("define i64 @\"" + std::string(Mangled) +
                                      "\"(i64 %p) {\n"
                                      "  ret i64 %p\n}\n",
                                  Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    llvm::Function *Glue = Module->getFunction(Mangled);
    ASSERT_NE(Glue, nullptr);
    rewrite_source::setOriginalVA(*Glue, 0x1100);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, nullptr, &Img, Glue));
    OS.flush();
    const size_t Declared = Source.find(" core_ptr_drop_in_place(");
    ASSERT_NE(Declared, NotFound) << Source;
    const size_t Labelled = Source.find(Label);
    ASSERT_NE(Labelled, NotFound) << Source;
    EXPECT_NE(Source.find(" core_ptr_drop_in_place(", Labelled), NotFound)
        << Source;
    // The image's own strlen keeps out of the C library's name.
    const BinaryImage Library = imageWith("strlen");
    auto CopyModule = llvm::parseAssemblyString(
        "define i64 @strlen(i64 %p) {\n  ret i64 %p\n}\n", Diagnostic, Context);
    ASSERT_TRUE(CopyModule) << Diagnostic.getMessage().str();
    llvm::Function *Copy = CopyModule->getFunction("strlen");
    ASSERT_NE(Copy, nullptr);
    rewrite_source::setOriginalVA(*Copy, 0x1100);
    Options.Image = &Library;
    std::string CopySource;
    llvm::raw_string_ostream CopyOS(CopySource);
    ASSERT_TRUE(LLVMCEmitter().emit(*CopyModule, CopyOS, Options, nullptr,
                                    &Library, Copy));
    CopyOS.flush();
    EXPECT_NE(CopySource.find(" strlen_1100("), NotFound) << CopySource;
    EXPECT_EQ(CopySource.find("__asm__(\"strlen\")"), NotFound) << CopySource;
  }
}
