//===- ItaniumSourceEHTests.cpp - C++ landing pads in translated C -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A C++ landing pad receives its exception and selector from the
/// personality routine. LLVM C states each call that may unwind into one as
/// a call of neverd_eh_invoke (resources/c-support/neverd_eh.h), whose frame
/// answers for the pad as __gxx_personality_v0 would and returns nonzero with
/// what the pad receives (lowerItaniumExceptions). The landing pad reads
/// those, and the C runs its exception paths as code. Before, LLVM C printed
/// each landing pad as a comment and the values it delivers as zero.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/ExceptionInfo.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace neverd;

// --- The values a landing pad reads ---------------------------------------

TEST(ItaniumSourceEH, PadReadsTakeTheValuesTheLandingPadDelivers) {
  // The handler reads the exception and the selector while the body is
  // emitted, before lowering makes the landing pad: the pad must store them
  // where those reads load, not in slots of its own that nothing reads. The
  // handler stores what it read through its two parameters.
  constexpr va_t FunctionVA = 0x401000;
  constexpr va_t MayThrowVA = 0x402000;
  MedFunc Func;
  Func.Entry = FunctionVA;
  Func.Name = "itanium_pad_reads";
  Func.ReturnType = NdType::makeVoid();
  MedVar Sinks[2];
  for (int I = 0; I < 2; ++I) {
    Sinks[I].Kind = MedVar::Param;
    Sinks[I].TheArch = Arch::X64;
    Sinks[I].Id = I;
    Sinks[I].Size = 8;
    Sinks[I].RegOff = I == 0 ? x86reg::RDI : x86reg::RSI;
    Func.Params.push_back(Sinks[I]);
  }

  MedBlock Protected;
  Protected.Id = 0;
  Protected.StartAddr = FunctionVA;
  Protected.EndAddr = FunctionVA + 0x10;
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = FunctionVA + 4;
  Call.addInput(MedVar::makeConst(MayThrowVA, 8));
  Protected.Ops.push_back(std::move(Call));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = FunctionVA + 8;
  Protected.Ops.push_back(std::move(Return));

  MedBlock Handler;
  Handler.Id = 1;
  Handler.StartAddr = FunctionVA + 0x20;
  Handler.EndAddr = FunctionVA + 0x30;
  MedVar Exception;
  Exception.Kind = MedVar::EHException;
  Exception.Size = 8;
  MedVar Selector;
  Selector.Kind = MedVar::EHSelector;
  Selector.Size = 4;
  for (int I = 0; I < 2; ++I) {
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.Addr = Handler.StartAddr + I;
    Store.addInput(Sinks[I]);
    Store.addInput(I == 0 ? Exception : Selector);
    Handler.Ops.push_back(std::move(Store));
  }
  MedOp HandlerReturn;
  HandlerReturn.Opcode = NdOp::RETURN;
  HandlerReturn.Addr = Handler.StartAddr + 4;
  Handler.Ops.push_back(std::move(HandlerReturn));
  Func.Blocks.push_back(std::move(Protected));
  Func.Blocks.push_back(std::move(Handler));

  ExceptionFunction EH;
  EH.CodeRange = {FunctionVA, FunctionVA + 0x30};
  EH.Encoding = ExceptionEncoding::DwarfFDE;
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.Personality = ExceptionPersonality::GxxPersonalityV0;
  EH.Itanium.emplace();
  EH.Itanium->IsCallSiteAddressForm = true;
  ItaniumCallSite Site;
  Site.GuardedRange = {FunctionVA, FunctionVA + 0x10};
  Site.LandingPadVA = FunctionVA + 0x20;
  EH.Itanium->CallSites.push_back(Site);
  Func.ExceptionMetadata = std::move(EH);

  llvm::LLVMContext Context;
  auto Module = MedLLVMEmitter().emit({Func}, Context, "itanium-pad-reads",
                                      Arch::X64, {{MayThrowVA, "may_throw"}},
                                      nullptr, BinaryFormat::ELF);
  ASSERT_NE(Module, nullptr);
  std::string Verification;
  llvm::raw_string_ostream VerificationOS(Verification);
  ASSERT_FALSE(llvm::verifyModule(*Module, &VerificationOS)) << Verification;
  llvm::Function *Emitted = Module->getFunction(Func.Name);
  ASSERT_NE(Emitted, nullptr);
  ASSERT_EQ(Emitted->arg_size(), 2u);

  auto Stripped = [](const llvm::Value *Value) {
    while (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Value))
      Value = Cast->getOperand(0);
    return Value;
  };
  // Where the landing pad stores each of its two values, and what the
  // handler stores through each parameter.
  const llvm::Value *PadSlots[2] = {nullptr, nullptr};
  const llvm::Value *Handed[2] = {nullptr, nullptr};
  for (llvm::Instruction &Instruction : llvm::instructions(*Emitted)) {
    const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Instruction);
    if (!Store)
      continue;
    const auto *Extract = llvm::dyn_cast<llvm::ExtractValueInst>(
        Stripped(Store->getValueOperand()));
    if (Extract &&
        llvm::isa<llvm::LandingPadInst>(Extract->getAggregateOperand())) {
      PadSlots[Extract->getIndices()[0]] = Store->getPointerOperand();
      continue;
    }
    for (unsigned I = 0; I < 2; ++I)
      if (Stripped(Store->getPointerOperand()) == Emitted->getArg(I))
        Handed[I] = Stripped(Store->getValueOperand());
  }
  for (unsigned I = 0; I < 2; ++I) {
    SCOPED_TRACE(I == 0 ? "exception" : "selector");
    ASSERT_NE(PadSlots[I], nullptr);
    ASSERT_NE(Handed[I], nullptr);
    const auto *Load = llvm::dyn_cast<llvm::LoadInst>(Handed[I]);
    ASSERT_NE(Load, nullptr);
    EXPECT_EQ(Load->getPointerOperand(), PadSlots[I]);
  }
}

TEST(ItaniumSourceEH, ARustPadStatesItsFirstActionAlone) {
  // rust_eh_personality reads a call site's first action alone, so the pad
  // states that action: a catch ahead of a cleanup catches, and a cleanup
  // ahead of a catch only cleans up. A whole image lifts the routine itself,
  // of whatever type its body takes, and its functions name it as theirs.
  constexpr va_t FunctionVA = 0x401000;
  constexpr va_t MayThrowVA = 0x402000;
  constexpr va_t PersonalityVA = 0x403000;
  for (const bool CatchFirst : {true, false}) {
    SCOPED_TRACE(CatchFirst ? "catch first" : "cleanup first");
    MedFunc Personality;
    Personality.Entry = PersonalityVA;
    Personality.Name = "rust_eh_personality";
    Personality.ReturnType = NdType::makeVoid();
    for (int I = 0; I < 2; ++I) {
      MedVar Param;
      Param.Kind = MedVar::Param;
      Param.TheArch = Arch::X64;
      Param.Id = I;
      Param.Size = 8;
      Param.RegOff = I == 0 ? x86reg::RDI : x86reg::RSI;
      Personality.Params.push_back(Param);
    }
    MedBlock Routine;
    Routine.Id = 0;
    Routine.StartAddr = PersonalityVA;
    Routine.EndAddr = PersonalityVA + 4;
    MedOp Done;
    Done.Opcode = NdOp::RETURN;
    Done.Addr = PersonalityVA;
    Routine.Ops.push_back(std::move(Done));
    Personality.Blocks.push_back(std::move(Routine));

    MedFunc Func;
    Func.Entry = FunctionVA;
    Func.Name = "rust_pads";
    Func.ReturnType = NdType::makeVoid();
    MedBlock Protected;
    Protected.Id = 0;
    Protected.StartAddr = FunctionVA;
    Protected.EndAddr = FunctionVA + 0x10;
    MedOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = FunctionVA + 4;
    Call.addInput(MedVar::makeConst(MayThrowVA, 8));
    Protected.Ops.push_back(std::move(Call));
    MedOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = FunctionVA + 8;
    Protected.Ops.push_back(std::move(Return));
    MedBlock Pad;
    Pad.Id = 1;
    Pad.StartAddr = FunctionVA + 0x20;
    Pad.EndAddr = FunctionVA + 0x30;
    MedOp PadReturn;
    PadReturn.Opcode = NdOp::RETURN;
    PadReturn.Addr = Pad.StartAddr;
    Pad.Ops.push_back(std::move(PadReturn));
    Func.Blocks.push_back(std::move(Protected));
    Func.Blocks.push_back(std::move(Pad));

    ExceptionFunction EH;
    EH.CodeRange = {FunctionVA, FunctionVA + 0x30};
    EH.Encoding = ExceptionEncoding::DwarfFDE;
    EH.ParseStatus = ExceptionParseStatus::Complete;
    EH.Personality = ExceptionPersonality::RustEhPersonality;
    EH.Itanium.emplace();
    EH.Itanium->IsCallSiteAddressForm = true;
    ItaniumCallSite Site;
    Site.GuardedRange = {FunctionVA, FunctionVA + 0x10};
    Site.LandingPadVA = FunctionVA + 0x20;
    Site.FirstActionOffset = 0;
    EH.Itanium->CallSites.push_back(Site);
    for (int I = 0; I < 2; ++I) {
      ItaniumAction Action;
      Action.TableOffset = I * 2;
      Action.TypeFilter = (I == 0) == CatchFirst ? 1 : 0;
      if (I == 0)
        Action.NextActionOffset = 2;
      EH.Itanium->Actions.push_back(Action);
    }
    ItaniumTypeEntry AnyException;
    AnyException.Index = 1;
    AnyException.IsCatchAll = true;
    EH.Itanium->TypeTable.push_back(AnyException);
    Func.ExceptionMetadata = std::move(EH);

    llvm::LLVMContext Context;
    auto Module = MedLLVMEmitter().emit(
        {Personality, Func}, Context, "rust-pads", Arch::X64,
        {{MayThrowVA, "may_throw"}}, nullptr, BinaryFormat::ELF);
    ASSERT_NE(Module, nullptr);
    std::string Verification;
    llvm::raw_string_ostream VerificationOS(Verification);
    ASSERT_FALSE(llvm::verifyModule(*Module, &VerificationOS)) << Verification;
    llvm::Function *Emitted = Module->getFunction(Func.Name);
    ASSERT_NE(Emitted, nullptr);
    const llvm::LandingPadInst *Landing = nullptr;
    for (llvm::Instruction &Instruction : llvm::instructions(*Emitted))
      if (const auto *Found =
              llvm::dyn_cast<llvm::LandingPadInst>(&Instruction))
        Landing = Found;
    ASSERT_NE(Landing, nullptr);
    EXPECT_EQ(Landing->isCleanup(), !CatchFirst);
    ASSERT_EQ(Landing->getNumClauses(), CatchFirst ? 1u : 0u);
    if (CatchFirst)
      EXPECT_TRUE(Landing->isCatch(0));
    EXPECT_EQ(Emitted->getPersonalityFn(),
              Module->getFunction(Personality.Name));
  }
}

// --- LLVM C of landing pads -----------------------------------------------

constexpr const char *Prelude = R"ir(
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
@_ZTIi = external constant i8
@_ZTId = external constant i8
declare i32 @__gxx_personality_v0(...)
declare i32 @may_throw(i32)
declare void @use(ptr, i32)
declare ptr @__cxa_begin_catch(ptr)
declare void @__cxa_end_catch()
declare void @_Unwind_Resume(ptr)
)ir";

struct Printed {
  std::string Source;
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  std::set<std::string> Support;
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
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.RefusedDefinitions = &Result.Refused;
  Options.SupportFiles = &Result.Support;
  EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  OS.flush();
  return Result;
}

/// The lifter's metadata of a function whose one clause catches int: its
/// Itanium attachment and the type entry the clause names.
constexpr const char *kTypes =
    "!0 = !{!1}\n!1 = !{ptr @_ZTIi, i64 1, !\"_ZTIi\"}\n"
    "!9 = !{!\"__gxx_personality_v0\", i32 1, i32 0, i32 1, i32 1}\n";

/// A function catching int with a cleanup, as clang lays it out.
std::string catchingFunction(llvm::StringRef Clauses, llvm::StringRef Types) {
  return (R"ir(
define i32 @f(i32 %a) personality ptr @__gxx_personality_v0 !neverd.itanium.eh !9 !neverd.itanium.types !0 {
entry:
  %r = invoke i32 @may_throw(i32 %a) to label %done unwind label %pad
done:
  ret i32 %r
pad:
  %lp = landingpad { ptr, i32 } )ir" +
          Clauses + R"ir(
  %ex = extractvalue { ptr, i32 } %lp, 0
  %sel = extractvalue { ptr, i32 } %lp, 1
  %is = icmp eq i32 %sel, 1
  br i1 %is, label %caught, label %resume
caught:
  %obj = call ptr @__cxa_begin_catch(ptr %ex)
  call void @use(ptr %obj, i32 %sel)
  call void @__cxa_end_catch()
  ret i32 7
resume:
  resume { ptr, i32 } %lp
}
)ir" + Types)
      .str();
}

TEST(ItaniumSourceEH, AnInvokeCallsThroughTheSupportRoutine) {
  const Printed Unit =
      print(catchingFunction("cleanup catch ptr @_ZTIi", kTypes));
  ASSERT_TRUE(Unit.Refused.empty()) << Unit.Refused.front().Reason;
  const llvm::StringRef Source(Unit.Source);
  // The pad's clause: a catch of int, delivered with filter 1, and a cleanup.
  EXPECT_TRUE(Source.contains("neverd_eh_invoke(")) << Unit.Source;
  EXPECT_TRUE(Source.contains("f_eh_call_1(")) << Unit.Source;
  // One catch clause, of int (`int_typeinfo` names `_ZTIi` with no image),
  // delivered with filter 1, and a cleanup.
  EXPECT_TRUE(Source.contains("_clauses[1] = ")) << Unit.Source;
  EXPECT_TRUE(Source.contains("_typeinfo, 1}")) << Unit.Source;
  EXPECT_TRUE(Source.contains("_clauses, 1, 1}")) << Unit.Source;
  EXPECT_TRUE(Source.contains("_Unwind_Resume(")) << Unit.Source;
  EXPECT_FALSE(Source.contains("landingpad")) << Unit.Source;
  EXPECT_FALSE(Source.contains("unhandled")) << Unit.Source;
  // The unit names the support library it calls into.
  EXPECT_EQ(Unit.Support,
            (std::set<std::string>{"neverd_eh.h", "neverd_eh_itanium.cpp",
                                   "neverd_eh_x86_64.S"}));
}

TEST(ItaniumSourceEH, ADefinitionLeftOutAfterItsPadsLowerNamesNoSupport) {
  // The pads lower, then the C of the exchange fails: the unit leaves the
  // definition out, and with it its call into the support library.
  std::string Body = catchingFunction("cleanup catch ptr @_ZTIi", kTypes);
  const std::string Done = "done:\n  ret i32 %r\n";
  ASSERT_NE(Body.find(Done), std::string::npos);
  Body.replace(Body.find(Done), Done.size(),
               "done:\n  %x = cmpxchg ptr @slot, i64 0, i64 1 "
               "syncscope(\"singlethread\") seq_cst seq_cst\n"
               "  ret i32 %r\n");
  const Printed Unit = print("@slot = global i64 0\n" + Body);
  ASSERT_EQ(Unit.Refused.size(), 1u) << Unit.Source;
  EXPECT_EQ(Unit.Refused.front().Reason, "unsupported LLVM C cmpxchg shape");
  // No code the unit prints calls through the routine: only its declaration
  // names it.
  llvm::SmallVector<llvm::StringRef> Lines;
  llvm::StringRef(Unit.Source).split(Lines, '\n');
  for (const llvm::StringRef Line : Lines)
    if (Line.contains("neverd_eh_invoke("))
      EXPECT_TRUE(Line.trim().starts_with("uint32_t neverd_eh_invoke("))
          << Line.str();
  EXPECT_TRUE(Unit.Support.empty()) << Unit.Source;
}

TEST(ItaniumSourceEH, EveryInvokeAfterAnEntryInvokeCallsThroughTheRoutine) {
  // The entry block is the first invoke: the allocations made for the
  // later invokes go before an instruction the rewrite keeps.
  const Printed Unit = print(R"ir(
define i32 @f(i32 %a) personality ptr @__gxx_personality_v0 !neverd.itanium.eh !9 !neverd.itanium.types !0 {
entry:
  %r = invoke i32 @may_throw(i32 %a) to label %second unwind label %pad
second:
  %s = invoke i32 @may_throw(i32 %r) to label %third unwind label %pad
third:
  %t = invoke i32 @may_throw(i32 %s) to label %done unwind label %pad
done:
  ret i32 %t
pad:
  %lp = landingpad { ptr, i32 } catch ptr null
  %ex = extractvalue { ptr, i32 } %lp, 0
  %obj = call ptr @__cxa_begin_catch(ptr %ex)
  call void @__cxa_end_catch()
  ret i32 7
}
!0 = !{!1}
!1 = !{ptr null, i64 1, !""}
!9 = !{!"__gxx_personality_v0", i32 1, i32 0, i32 3, i32 3}
)ir");
  ASSERT_TRUE(Unit.Refused.empty()) << Unit.Refused.front().Reason;
  const llvm::StringRef Source(Unit.Source);
  for (const char *Thunk : {"f_eh_call_1(", "f_eh_call_2(", "f_eh_call_3("})
    EXPECT_TRUE(Source.contains(Thunk)) << Thunk << "\n" << Unit.Source;
  // A catch of any exception, delivered with filter 1.
  EXPECT_TRUE(Source.contains("{1, ((void*)0), 1}")) << Unit.Source;
}

TEST(ItaniumSourceEH, AnExceptionSpecificationLeavesTheFunctionOut) {
  const Printed Unit =
      print(catchingFunction("filter [1 x ptr] [ptr @_ZTIi]", kTypes));
  ASSERT_EQ(Unit.Refused.size(), 1u) << Unit.Source;
  // Nothing the unit prints calls into the support library.
  EXPECT_TRUE(Unit.Support.empty()) << Unit.Source;
  EXPECT_NE(Unit.Refused.front().Reason.find("exception specification"),
            std::string::npos)
      << Unit.Refused.front().Reason;
}

TEST(ItaniumSourceEH, ACatchOfATypeTheTableLacksLeavesTheFunctionOut) {
  const Printed Unit = print(catchingFunction("catch ptr @_ZTId", kTypes));
  ASSERT_EQ(Unit.Refused.size(), 1u) << Unit.Source;
  EXPECT_NE(Unit.Refused.front().Reason.find("no type entry"),
            std::string::npos)
      << Unit.Refused.front().Reason;
}

// --- Translated C that runs ------------------------------------------------

#if defined(__x86_64__) && defined(__linux__) && defined(__GLIBCXX__)
#define NEVERD_ITANIUM_SOURCE_EH_RUNS 1
#endif

/// The scalar fixture of the C++ exception lowering: exception_demo is the
/// function translated; main and the cleanup's destructor, defined out of
/// line so the translated function can call it, are the program around it.
constexpr const char *ScalarFixture = R"cpp(
#include <cstdio>

struct Cleanup {
    ~Cleanup();
};
Cleanup::~Cleanup() { std::puts("cleanup"); }

#ifndef NEVERD_TRANSLATED
extern "C" int exception_demo(int fail) {
    try {
        Cleanup local;
        if (fail)
            throw 42;
        return 0;
    } catch (int value) {
        std::printf("caught %d\n", value);
        return value;
    }
}
#else
extern "C" int exception_demo(int fail);
#endif

int main() {
    std::printf("normal = %d\n", exception_demo(0));
    std::printf("exception = %d\n", exception_demo(1));
}
)cpp";

/// A scratch directory removed with its files.
struct Scratch {
  llvm::SmallString<128> Path;
  Scratch() {
    if (llvm::sys::fs::createUniqueDirectory("neverd-itanium-source-eh", Path))
      Path.clear();
  }
  ~Scratch() {
    if (!Path.empty())
      (void)llvm::sys::fs::remove_directories(Path);
  }
  std::string file(llvm::StringRef Name) const {
    llvm::SmallString<128> File(Path);
    llvm::sys::path::append(File, Name);
    return File.str().str();
  }
};

bool writeFile(const std::string &Path, llvm::StringRef Text) {
  std::error_code EC;
  llvm::raw_fd_ostream OS(Path, EC);
  if (EC)
    return false;
  OS << Text;
  return true;
}

/// Runs \p Program with \p Args; its exit status, with what it printed in
/// \p Output.
int run(llvm::StringRef Program, std::vector<std::string> Args,
        const Scratch &Dir, std::string &Output) {
  const std::string Captured = Dir.file("output.txt");
  (void)llvm::sys::fs::remove(Captured);
  std::vector<llvm::StringRef> Argv{Program};
  for (const std::string &Arg : Args)
    Argv.push_back(Arg);
  std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, llvm::StringRef(Captured), llvm::StringRef(Captured)};
  std::string Error;
  const int Status = llvm::sys::ExecuteAndWait(Program, Argv, std::nullopt,
                                               Redirects, 240, 0, &Error);
  Output = Error;
  if (auto Buffer = llvm::MemoryBuffer::getFile(Captured))
    Output += (*Buffer)->getBuffer().str();
  return Status;
}

/// \p Source without its comments: the exception flow must be code.
std::string withoutComments(const std::string &Source) {
  return std::regex_replace(
      std::regex_replace(Source, std::regex(R"(/\*[\s\S]*?\*/)"), " "),
      std::regex(R"(//[^\n]*)"), "");
}

/// Builds \p Fixture at -O0 and -O2, translates each of \p Functions to
/// LLVM C and to HighC, and runs, for each, the program with those functions
/// taken from the C (with its comments left out), the rest of \p Fixture (built
/// with NEVERD_TRANSLATED defined, so that it declares them only) and the
/// exception support library: what it prints must be what the original
/// prints, which must be \p Expected.
void expectTranslatedRunsAsOriginal(const char *Fixture,
                                    std::vector<std::string> Functions,
                                    const std::string &Expected) {
#ifndef NEVERD_ITANIUM_SOURCE_EH_RUNS
  GTEST_SKIP() << "runs the translated C on x86-64 Linux with libstdc++";
#else
  const std::string Clang = NEVERD_TEST_CLANG;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang))
    GTEST_SKIP() << "no host clang";
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  // The support library is the copy the CLI writes beside the C.
  const std::string Support = Dir.file("support");
  const std::string Source = Dir.file("fixture.cpp");
  ASSERT_TRUE(writeFile(Source, Fixture));
  for (const char *Level : {"-O0", "-O2"})
    for (const bool LLVMC : {true, false}) {
      SCOPED_TRACE(Level);
      SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
      std::string Output;
      const std::string Original = Dir.file("original");
      ASSERT_EQ(run(Clang,
                    {"--driver-mode=g++", "-std=c++17", Level, "-g", Source,
                     "-o", Original},
                    Dir, Output),
                0)
          << Output;
      std::string Printed;
      ASSERT_EQ(run(Original, {}, Dir, Printed), 0) << Printed;
      ASSERT_EQ(Printed, Expected);

      std::vector<std::string> Link{"--driver-mode=g++",
                                    "-std=c++17",
                                    Level,
                                    "-DNEVERD_TRANSLATED",
                                    "-I",
                                    Support,
                                    Source};
      for (const std::string &Function : Functions) {
        SCOPED_TRACE(Function);
        const std::string C = Dir.file(Function + ".c");
        std::vector<std::string> Decompile{"decompile", "--func", Function,
                                           "--support-dir", Support};
        if (LLVMC)
          Decompile.push_back("--llvm");
        Decompile.insert(Decompile.end(), {"--language=c", "-o", C, Original});
        ASSERT_EQ(run(NEVERD_BINARY, Decompile, Dir, Output), 0) << Output;
        auto Text = llvm::MemoryBuffer::getFile(C);
        ASSERT_TRUE(static_cast<bool>(Text));
        const std::string Translated = (*Text)->getBuffer().str();
        EXPECT_TRUE(llvm::StringRef(Translated).contains("neverd_eh_invoke("))
            << Translated;
        EXPECT_TRUE(
            llvm::StringRef(Translated)
                .contains(
                    "/* neverd.support: neverd_eh.h neverd_eh_itanium.cpp "
                    "neverd_eh_x86_64.S "))
            << Translated;
        const std::string Stripped = Dir.file(Function + "_code.c");
        ASSERT_TRUE(writeFile(Stripped, withoutComments(Translated)));
        const std::string Object = Dir.file(Function + ".o");
        ASSERT_EQ(run(Clang,
                      {"-std=c11", Level, "-funwind-tables",
                       "-fno-strict-aliasing", "-c", Stripped, "-o", Object},
                      Dir, Output),
                  0)
            << Output << Translated;
        Link.push_back(Object);
      }
      const std::string Program = Dir.file("translated");
      for (const char *File : {"/neverd_eh_itanium.cpp", "/neverd_eh_x86_64.S"})
        Link.push_back(Support + File);
      Link.insert(Link.end(), {"-o", Program});
      ASSERT_EQ(run(Clang, Link, Dir, Output), 0) << Output;
      std::string Actual;
      EXPECT_EQ(run(Program, {}, Dir, Actual), 0) << Actual;
      EXPECT_EQ(Actual, Expected);
    }
#endif
}

TEST(ItaniumSourceEH, TheScalarFixtureRunsAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(
      ScalarFixture, {"exception_demo"},
      "cleanup\nnormal = 0\ncleanup\ncaught 42\nexception = 42\n");
}

/// The required native boundaries: an original C++ helper throws an int
/// through a translated cleanup frame into a translated catch, and an
/// original C++ caller catches what a translated function throws, with
/// each frame's objects destroyed in order and std::uncaught_exceptions()
/// observing the exception between its throw and its catch.
constexpr const char *BoundaryFixture = R"cpp(
#include <cstdio>
#include <exception>

struct Probe {
    int id;
    ~Probe();
};
Probe::~Probe() {
    std::printf("~probe %d uncaught=%d\n", id, std::uncaught_exceptions());
}

extern "C" __attribute__((noinline)) void native_throw(int value) {
    throw value;
}

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) int translated_inner(int value) {
    Probe probe{1};
    native_throw(value);
    return 0;
}

extern "C" __attribute__((noinline)) int translated_outer(int value) {
    try {
        Probe probe{2};
        return translated_inner(value);
    } catch (int caught) {
        std::printf("caught %d uncaught=%d\n", caught,
                    std::uncaught_exceptions());
        return caught + 1;
    }
}

extern "C" __attribute__((noinline)) void translated_throw(int value) {
    Probe probe{3};
    throw value * 2;
}
#else
extern "C" int translated_outer(int value);
extern "C" void translated_throw(int value);
#endif

int main() {
    std::printf("outer = %d\n", translated_outer(5));
    try {
        translated_throw(21);
    } catch (int caught) {
        std::printf("native caught %d uncaught=%d\n", caught,
                    std::uncaught_exceptions());
    }
}
)cpp";

TEST(ItaniumSourceEH, NativeAndTranslatedFramesShareTheUnwind) {
  expectTranslatedRunsAsOriginal(
      BoundaryFixture,
      {"translated_inner", "translated_outer", "translated_throw"},
      "~probe 1 uncaught=1\n~probe 2 uncaught=1\ncaught 5 uncaught=0\n"
      "outer = 6\n~probe 3 uncaught=1\nnative caught 42 uncaught=0\n");
}

/// C compiled with -fexceptions: a frame whose cleanup __gcc_personality_v0
/// runs while a C++ exception passes it, on to an original C++ catch.
constexpr const char *CleanupFixtureC = R"c(
#include <stdio.h>

extern void may_throw(int value);
void report(int *value) { printf("cleanup %d\n", *value); }

#ifndef NEVERD_TRANSLATED
__attribute__((noinline)) int c_frame(int value) {
    int guard __attribute__((cleanup(report))) = value;
    may_throw(value);
    return value + 1;
}
#endif
)c";

constexpr const char *CleanupFixtureCxx = R"cpp(
#include <cstdio>

extern "C" int c_frame(int value);
extern "C" void may_throw(int value) {
    if (value)
        throw value;
}

int main() {
    std::printf("normal = %d\n", c_frame(0));
    try {
        c_frame(5);
    } catch (int caught) {
        std::printf("caught %d\n", caught);
    }
}
)cpp";

TEST(ItaniumSourceEH, AC_FrameCleansUpAsTheOriginalDoes) {
#ifndef NEVERD_ITANIUM_SOURCE_EH_RUNS
  GTEST_SKIP() << "runs the translated C on x86-64 Linux with libstdc++";
#else
  const std::string Clang = NEVERD_TEST_CLANG;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang))
    GTEST_SKIP() << "no host clang";
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Support = Dir.file("support");
  const std::string CSource = Dir.file("frame.c");
  const std::string CxxSource = Dir.file("main.cpp");
  ASSERT_TRUE(writeFile(CSource, CleanupFixtureC));
  ASSERT_TRUE(writeFile(CxxSource, CleanupFixtureCxx));
  const std::string Expected = "cleanup 0\nnormal = 1\ncleanup 5\ncaught 5\n";
  for (const char *Level : {"-O0", "-O2"})
    for (const bool LLVMC : {true, false}) {
      SCOPED_TRACE(Level);
      SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
      std::string Output;
      const std::string Original = Dir.file("original");
      ASSERT_EQ(run(Clang,
                    {"-std=c11", Level, "-g", "-fexceptions", "-c", CSource,
                     "-o", Dir.file("frame.o")},
                    Dir, Output),
                0)
          << Output;
      ASSERT_EQ(run(Clang,
                    {"--driver-mode=g++", "-std=c++17", Level, CxxSource,
                     Dir.file("frame.o"), "-o", Original},
                    Dir, Output),
                0)
          << Output;
      std::string Printed;
      ASSERT_EQ(run(Original, {}, Dir, Printed), 0) << Printed;
      ASSERT_EQ(Printed, Expected);

      const std::string C = Dir.file("c_frame.c");
      std::vector<std::string> Decompile{"decompile", "--func", "c_frame",
                                         "--support-dir", Support};
      if (LLVMC)
        Decompile.push_back("--llvm");
      Decompile.insert(Decompile.end(), {"--language=c", "-o", C, Original});
      ASSERT_EQ(run(NEVERD_BINARY, Decompile, Dir, Output), 0) << Output;
      auto Text = llvm::MemoryBuffer::getFile(C);
      ASSERT_TRUE(static_cast<bool>(Text));
      const std::string Translated = (*Text)->getBuffer().str();
      EXPECT_TRUE(llvm::StringRef(Translated).contains("neverd_eh_invoke("))
          << Translated;
      const std::string Stripped = Dir.file("c_frame_code.c");
      ASSERT_TRUE(writeFile(Stripped, withoutComments(Translated)));
      ASSERT_EQ(
          run(Clang,
              {"-std=c11", Level, "-funwind-tables", "-fno-strict-aliasing",
               "-c", Stripped, "-o", Dir.file("c_frame.o")},
              Dir, Output),
          0)
          << Output << Translated;
      ASSERT_EQ(run(Clang,
                    {"-std=c11", Level, "-DNEVERD_TRANSLATED", "-c", CSource,
                     "-o", Dir.file("rest.o")},
                    Dir, Output),
                0)
          << Output;
      const std::string Program = Dir.file("translated");
      ASSERT_EQ(run(Clang,
                    {"--driver-mode=g++", "-std=c++17", Level, "-I", Support,
                     CxxSource, Dir.file("rest.o"), Dir.file("c_frame.o"),
                     Support + "/neverd_eh_itanium.cpp",
                     Support + "/neverd_eh_x86_64.S", "-o", Program},
                    Dir, Output),
                0)
          << Output;
      std::string Actual;
      EXPECT_EQ(run(Program, {}, Dir, Actual), 0) << Actual;
      EXPECT_EQ(Actual, Expected) << Translated;
    }
#endif
}

/// A Rust panic through translated frames: inner's Noisy is dropped while
/// the panic passes it, outer's catch_unwind takes it and reads its payload,
/// and a panic of inner alone reaches main's own catch_unwind. Each function
/// the C translates calls only what the rest of the program has too: the
/// panic and the prints are exported functions, and main takes the drop glue
/// of a Noisy and of a payload box. At -O2 the catch_unwind is outer's own
/// landing pad.
constexpr const char *RustFixture = R"rust(
use std::panic;

#[no_mangle]
#[inline(never)]
pub extern "C" fn noisy_dropped(id: i32) {
    println!("drop {}", id);
}

pub struct Noisy(pub i32);
impl Drop for Noisy {
    #[inline(always)]
    fn drop(&mut self) {
        noisy_dropped(self.0);
    }
}

#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn rust_raise(value: i32) -> i32 {
    if value != 0 {
        panic::panic_any(value);
    }
    value
}

#[cfg(not(translated))]
#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn inner(fail: i32) -> i32 {
    let _a = Noisy(1);
    rust_raise(fail) + 7
}

#[cfg(not(translated))]
#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn outer(fail: i32) -> i32 {
    let _b = Noisy(2);
    match panic::catch_unwind(|| inner(fail)) {
        Ok(v) => v,
        Err(payload) => match payload.downcast::<i32>() {
            Ok(v) => -*v,
            Err(_) => -1000,
        },
    }
}

#[cfg(translated)]
extern "C-unwind" {
    fn inner(fail: i32) -> i32;
    fn outer(fail: i32) -> i32;
}

#[allow(unused_unsafe)]
fn call_outer(v: i32) -> i32 {
    unsafe { outer(v) }
}

#[allow(unused_unsafe)]
fn call_inner(v: i32) -> i32 {
    unsafe { inner(v) }
}

fn main() {
    // The drop glue the translated functions call, which the rest of the
    // program then holds too.
    std::hint::black_box(std::ptr::drop_in_place::<Noisy> as unsafe fn(*mut Noisy));
    std::hint::black_box(
        std::ptr::drop_in_place::<Box<dyn std::any::Any + Send>>
            as unsafe fn(*mut Box<dyn std::any::Any + Send>),
    );
    panic::set_hook(Box::new(|_| println!("hook")));
    {
        let _first = Noisy(0);
    }
    println!("normal = {}", call_outer(0));
    println!("panic = {}", call_outer(3));
    match panic::catch_unwind(|| call_inner(5)) {
        Ok(v) => println!("returned {}", v),
        Err(payload) => match payload.downcast::<i32>() {
            Ok(v) => println!("main caught {}", *v),
            Err(_) => println!("main caught something else"),
        },
    }
}
)rust";

/// The functions of \p Image by symbol: address, and whether no other object
/// can name them (a local symbol, as a crate's own generic instance is).
struct ImageFunction {
  uint64_t Address = 0;
  bool Local = false;
};
std::map<std::string, ImageFunction> imageFunctions(const std::string &Image) {
  std::map<std::string, ImageFunction> Functions;
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return Functions;
  }
  for (const llvm::object::SymbolRef &Symbol : Binary->getBinary()->symbols()) {
    auto Name = Symbol.getName();
    auto Address = Symbol.getAddress();
    auto Type = Symbol.getType();
    auto Flags = Symbol.getFlags();
    if (!Name || !Address || !Type || !Flags ||
        *Type != llvm::object::SymbolRef::ST_Function || Name->empty()) {
      if (!Name)
        llvm::consumeError(Name.takeError());
      if (!Address)
        llvm::consumeError(Address.takeError());
      if (!Type)
        llvm::consumeError(Type.takeError());
      if (!Flags)
        llvm::consumeError(Flags.takeError());
      continue;
    }
    Functions[Name->str()] = {*Address,
                              !(*Flags & llvm::object::SymbolRef::SF_Global)};
  }
  return Functions;
}

/// The bytes of \p Image as its loadable segments lay them out from \p Base,
/// \p Size of them: what LLVM C reads as the original loaded image storage.
std::optional<std::string> imageStorage(const std::string &Image, uint64_t Base,
                                        uint64_t Size) {
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return std::nullopt;
  }
  const auto *ELF =
      llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(Binary->getBinary());
  if (!ELF)
    return std::nullopt;
  auto Headers = ELF->getELFFile().program_headers();
  if (!Headers) {
    llvm::consumeError(Headers.takeError());
    return std::nullopt;
  }
  std::string Bytes(Size, '\0');
  const llvm::StringRef File = ELF->getData();
  for (const auto &Header : *Headers) {
    if (Header.p_type != llvm::ELF::PT_LOAD || Header.p_vaddr < Base)
      continue;
    for (uint64_t I = 0; I < Header.p_filesz; ++I)
      if (Header.p_vaddr - Base + I < Size && Header.p_offset + I < File.size())
        Bytes[Header.p_vaddr - Base + I] = File[Header.p_offset + I];
  }
  return Bytes;
}

/// Builds the Rust \p Fixture with the host rustc at opt-level 2, translates
/// each of \p Functions, with each function of the image's own their C calls
/// that no other object can name (a crate's instance of generic drop glue),
/// to LLVM C and to HighC, and links that C, the original image storage LLVM
/// C reads and the support library with the rest of \p Fixture, built with
/// `--cfg translated` so that it declares them only. For each argument list
/// of \p Runs the program must print what the original prints and end as it
/// ends; the original must print \p Expected in the first run. \p Routes
/// lists the views to translate to: LLVM C (true) and HighC (false).
void expectTranslatedRustRunsAsOriginal(
    const char *Fixture, const std::vector<std::string> &Functions,
    const std::vector<std::vector<std::string>> &Runs,
    const std::string &Expected,
    const std::vector<bool> &Routes = {true, false}) {
#ifndef NEVERD_ITANIUM_SOURCE_EH_RUNS
  GTEST_SKIP() << "runs the translated C on x86-64 Linux";
#else
  const std::string Clang = NEVERD_TEST_CLANG;
  // The rustc the environment names, as the source dialect tests take it,
  // else one on PATH.
  std::string Rustc;
  if (const char *FromEnv = std::getenv("NEVERD_TEST_RUSTC"))
    Rustc = FromEnv;
  else if (auto Found = llvm::sys::findProgramByName("rustc"))
    Rustc = *Found;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang))
    GTEST_SKIP() << "no host clang";
  if (Rustc.empty() || !llvm::sys::fs::can_execute(Rustc))
    GTEST_SKIP() << "no host rustc";
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Support = Dir.file("support");
  const std::string Source = Dir.file("fixture.rs");
  ASSERT_TRUE(writeFile(Source, Fixture));
  std::string Output;
  const std::string Original = Dir.file("original");
  ASSERT_EQ(run(Rustc, {"-C", "opt-level=2", "-g", Source, "-o", Original}, Dir,
                Output),
            0)
      << Output;
  // What the original prints and how it ends, run by run.
  std::vector<std::pair<int, std::string>> Want;
  for (const auto &Args : Runs) {
    std::string Printed;
    const int Status = run(Original, Args, Dir, Printed);
    Want.emplace_back(Status, Printed);
  }
  ASSERT_EQ(Want.front().first, 0) << Want.front().second;
  ASSERT_EQ(Want.front().second, Expected);
  const auto Symbols = imageFunctions(Original);
  for (const std::string &Function : Functions)
    ASSERT_TRUE(Symbols.count(Function)) << Function;
  const std::regex Label(R"re(__asm__\("([^"]+)"\))re");
  const std::regex Storage(
      R"re(/\* neverd\.image: 0x([0-9A-Fa-f]+) \(original loaded image storage\) \*/\s*extern uint8_t (\w+)\[(\d+)\];)re");
  for (const bool LLVMC : Routes) {
    SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
    std::vector<std::string> Link{
        "-C", "opt-level=2",         "--cfg", "translated", Source,
        "-o", Dir.file("translated")};
    std::vector<std::string> Work = Functions;
    std::set<std::string> Chosen(Work.begin(), Work.end());
    std::map<std::string, std::pair<uint64_t, uint64_t>> Images;
    for (size_t Next = 0; Next < Work.size(); ++Next) {
      const std::string Function = Work[Next];
      SCOPED_TRACE(Function);
      const bool Asked = Next < Functions.size();
      const std::string Stem = "f" + std::to_string(Next);
      const std::string C = Dir.file(Stem + ".c");
      std::vector<std::string> Decompile{
          "decompile", "--func",
          Asked ? Function
                : "0x" + llvm::utohexstr(Symbols.at(Function).Address),
          "--support-dir", Support};
      if (LLVMC)
        Decompile.push_back("--llvm");
      Decompile.insert(Decompile.end(), {"--language=c", "-o", C, Original});
      ASSERT_EQ(run(NEVERD_BINARY, Decompile, Dir, Output), 0) << Output;
      auto Text = llvm::MemoryBuffer::getFile(C);
      ASSERT_TRUE(static_cast<bool>(Text));
      const std::string Translated = (*Text)->getBuffer().str();
      if (Asked) {
        EXPECT_TRUE(llvm::StringRef(Translated).contains("neverd_eh_invoke("))
            << Translated;
        EXPECT_TRUE(
            llvm::StringRef(Translated)
                .contains(
                    "/* neverd.support: neverd_eh.h neverd_eh_itanium.cpp "
                    "neverd_eh_x86_64.S "))
            << Translated;
      }
      for (std::sregex_iterator It(Translated.begin(), Translated.end(), Label),
           End;
           It != End; ++It) {
        const std::string Symbol = (*It)[1];
        auto Found = Symbols.find(Symbol);
        if (Found != Symbols.end() && Found->second.Local &&
            Chosen.insert(Symbol).second)
          Work.push_back(Symbol);
      }
      for (std::sregex_iterator
               It(Translated.begin(), Translated.end(), Storage),
           End;
           It != End; ++It)
        Images[(*It)[2]] = {std::stoull((*It)[1].str(), nullptr, 16),
                            std::stoull((*It)[3].str())};
      const std::string Stripped = Dir.file(Stem + "_code.c");
      ASSERT_TRUE(writeFile(Stripped, withoutComments(Translated)));
      const std::string Object = Dir.file(Stem + ".o");
      ASSERT_EQ(run(Clang,
                    {"-std=c11", "-O2", "-funwind-tables",
                     "-fno-strict-aliasing", "-c", Stripped, "-o", Object},
                    Dir, Output),
                0)
          << Output << Translated;
      Link.insert(Link.end(), {"-C", "link-arg=" + Object});
    }
    // The image storage the C reads, from the original's segments.
    for (const auto &[Name, Extent] : Images) {
      auto Bytes = imageStorage(Original, Extent.first, Extent.second);
      ASSERT_TRUE(Bytes.has_value());
      const std::string Raw = Dir.file(Name + ".bin");
      ASSERT_TRUE(writeFile(Raw, *Bytes));
      const std::string Assembly = Dir.file(Name + "_image.S");
      ASSERT_TRUE(writeFile(Assembly, ".section .rodata\n.globl " + Name +
                                          "\n.p2align 4\n" + Name +
                                          ":\n.incbin \"" + Raw + "\"\n"));
      ASSERT_EQ(run(Clang, {"-c", Assembly, "-o", Dir.file(Name + "_image.o")},
                    Dir, Output),
                0)
          << Output;
      Link.insert(Link.end(),
                  {"-C", "link-arg=" + Dir.file(Name + "_image.o")});
    }
    // The support library the CLI wrote, built as Rust links it: by the C++
    // driver.
    for (const char *File : {"neverd_eh_itanium.cpp", "neverd_eh_x86_64.S"}) {
      const std::string Object = Dir.file(std::string(File) + ".o");
      ASSERT_EQ(run(Clang,
                    {"--driver-mode=g++", "-O2", "-c", Support + "/" + File,
                     "-I", Support, "-o", Object},
                    Dir, Output),
                0)
          << Output;
      Link.insert(Link.end(), {"-C", "link-arg=" + Object});
    }
    Link.insert(Link.end(), {"-C", "link-arg=-lstdc++"});
    ASSERT_EQ(run(Rustc, Link, Dir, Output), 0) << Output;
    for (size_t I = 0; I < Runs.size(); ++I) {
      SCOPED_TRACE("run " + std::to_string(I));
      std::string Actual;
      EXPECT_EQ(run(Dir.file("translated"), Runs[I], Dir, Actual),
                Want[I].first)
          << Actual;
      EXPECT_EQ(Actual, Want[I].second);
    }
  }
#endif
}

TEST(ItaniumSourceEH, ARustPanicUnwindsAsTheOriginalDoes) {
  expectTranslatedRustRunsAsOriginal(
      RustFixture, {"inner", "outer"}, {{}},
      "drop 0\ndrop 1\ndrop 2\nnormal = 7\nhook\ndrop 1\ndrop 2\n"
      "panic = -3\nhook\ndrop 1\nmain caught 5\n");
}

/// A payload with a destructor that a translated catch_unwind catches and
/// resumes, and an `extern "C"` frame a panic must not leave.
constexpr const char *RustPayloadFixture = R"rust(
use std::panic::{self, AssertUnwindSafe};

pub struct Payload(pub i32);
impl Drop for Payload {
    fn drop(&mut self) {
        println!("payload {} dropped", self.0);
    }
}

#[no_mangle]
#[inline(never)]
pub extern "C" fn noisy_dropped(id: i32) {
    println!("drop {}", id);
}

pub struct Noisy(pub i32);
impl Drop for Noisy {
    #[inline(always)]
    fn drop(&mut self) {
        noisy_dropped(self.0);
    }
}

#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn raise_payload(value: i32) -> i32 {
    if value != 0 {
        panic::panic_any(Payload(value));
    }
    value
}

#[cfg(not(translated))]
#[no_mangle]
#[inline(never)]
pub extern "C-unwind" fn relay(value: i32) -> i32 {
    let _guard = Noisy(1);
    match panic::catch_unwind(AssertUnwindSafe(|| raise_payload(value))) {
        Ok(v) => v + 1,
        Err(payload) => panic::resume_unwind(payload),
    }
}

#[cfg(not(translated))]
#[no_mangle]
#[inline(never)]
pub extern "C" fn boundary(value: i32) -> i32 {
    let _guard = Noisy(2);
    raise_payload(value) + 1
}

#[cfg(translated)]
extern "C-unwind" {
    fn relay(value: i32) -> i32;
}

#[cfg(translated)]
extern "C" {
    fn boundary(value: i32) -> i32;
}

#[allow(unused_unsafe)]
fn call_relay(v: i32) -> i32 {
    unsafe { relay(v) }
}

#[allow(unused_unsafe)]
fn call_boundary(v: i32) -> i32 {
    unsafe { boundary(v) }
}

fn main() {
    std::hint::black_box(std::ptr::drop_in_place::<Payload> as unsafe fn(*mut Payload));
    std::hint::black_box(
        std::ptr::drop_in_place::<Box<dyn std::any::Any + Send>>
            as unsafe fn(*mut Box<dyn std::any::Any + Send>),
    );
    panic::set_hook(Box::new(|_| println!("hook")));
    if std::env::args().count() > 1 {
        println!("boundary = {}", call_boundary(5));
        return;
    }
    println!("normal = {}", call_relay(0));
    match panic::catch_unwind(|| call_relay(5)) {
        Ok(v) => println!("returned {}", v),
        Err(payload) => match payload.downcast::<Payload>() {
            Ok(caught) => println!("main caught {}", caught.0),
            Err(_) => println!("main caught another payload"),
        },
    }
    println!("done");
}
)rust";

TEST(ItaniumSourceEH, ARustPayloadIsResumedAndDroppedOnce) {
  // The payload's destructor runs once, after main takes it; the hook runs
  // for the panic and not for the resume.
  expectTranslatedRustRunsAsOriginal(
      RustPayloadFixture, {"relay", "boundary"}, {{}},
      "drop 1\nnormal = 1\nhook\ndrop 1\nmain caught 5\npayload 5 dropped\n"
      "done\n");
}

TEST(ItaniumSourceEH, ARustPanicIntoAnExternCFrameAborts) {
  // A panic into the `extern "C"` frame runs its drop, the hook again and
  // aborts, as in the original. The frame's alignment push saves the entry's
  // RAX, which the convention leaves unspecified, beside a local whose
  // address the cleanup's drop call passes on.
  expectTranslatedRustRunsAsOriginal(
      RustPayloadFixture, {"relay", "boundary"}, {{}, {"abort"}},
      "drop 1\nnormal = 1\nhook\ndrop 1\nmain caught 5\npayload 5 dropped\n"
      "done\n");
}

} // namespace
