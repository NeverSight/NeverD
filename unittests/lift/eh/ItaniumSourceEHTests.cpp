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

#include "OriginalImageStorage.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/backend/DmdCallSites.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/ExceptionInfo.h"
#include "neverd/sdk/SupportNote.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace neverd;
using namespace neverd::test;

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

TEST(ItaniumSourceEH, APartAPadJumpsToReadsWhatThePadDelivers) {
  // GCC 13 at -O2 moves a catch's dispatch to the function's cold part: the
  // landing pad copies the selector and jumps there. The part's blocks come
  // before the pad's, and only the pad, a root, reaches them, so HighIR built
  // the dispatch before the copy it inlines and compared a register nothing
  // set with 1: the C trapped.
  constexpr va_t FunctionVA = 0x401000;
  constexpr va_t ColdVA = 0x400F00;
  constexpr va_t PadVA = FunctionVA + 0x20;
  constexpr va_t MayThrowVA = 0x402000;
  MedFunc Func;
  Func.Entry = FunctionVA;
  Func.Name = "cold_dispatch";
  Func.ReturnType = NdType::makeInt(1, false);

  MedVar Selector;
  Selector.Kind = MedVar::EHSelector;
  Selector.Id = -1;
  Selector.Size = 4;
  MedVar Copied;
  Copied.Kind = MedVar::Reg;
  Copied.TheArch = Arch::X64;
  Copied.RegOff = x86reg::RDX;
  Copied.Id = 30;
  Copied.SSAVer = 2;
  Copied.Size = 8;
  MedVar Taken;
  Taken.Kind = MedVar::Temp;
  Taken.TheArch = Arch::X64;
  Taken.Id = 1;
  Taken.Size = 1;

  MedBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = FunctionVA;
  Entry.EndAddr = FunctionVA + 0x10;
  MedOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = FunctionVA + 4;
  Call.addInput(MedVar::makeConst(MayThrowVA, 8));
  Entry.Ops.push_back(std::move(Call));
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = FunctionVA + 8;
  Return.addInput(MedVar::makeConst(0, 1));
  Entry.Ops.push_back(std::move(Return));
  ExceptionalEdge Unwind;
  Unwind.BlockId = 2;
  Entry.ExceptionalSuccs.push_back(Unwind);

  MedBlock Cold;
  Cold.Id = 1;
  Cold.StartAddr = ColdVA;
  Cold.EndAddr = ColdVA + 0x10;
  Cold.Preds = {2};
  MedOp Compare;
  Compare.Opcode = NdOp::INT_EQUAL;
  Compare.Addr = ColdVA;
  Compare.Output = Taken;
  Compare.addInput(Copied);
  Compare.addInput(MedVar::makeConst(1, 8));
  Cold.Ops.push_back(std::move(Compare));
  MedOp ColdReturn;
  ColdReturn.Opcode = NdOp::RETURN;
  ColdReturn.Addr = ColdVA + 4;
  ColdReturn.addInput(Taken);
  Cold.Ops.push_back(std::move(ColdReturn));

  MedBlock Pad;
  Pad.Id = 2;
  Pad.StartAddr = PadVA;
  Pad.EndAddr = PadVA + 0x10;
  Pad.Succs = {1};
  ExceptionalEdge Landed;
  Landed.BlockId = 0;
  Pad.ExceptionalPreds.push_back(Landed);
  MedOp Copy;
  Copy.Opcode = NdOp::COPY;
  Copy.Addr = PadVA;
  Copy.OriginSeq = -1;
  Copy.Output = Copied;
  Copy.addInput(Selector);
  Pad.Ops.push_back(std::move(Copy));
  MedOp Jump;
  Jump.Opcode = NdOp::BRANCH;
  Jump.Addr = PadVA + 4;
  Jump.addInput(MedVar::makeConst(ColdVA, 8));
  Pad.Ops.push_back(std::move(Jump));

  Func.Blocks.push_back(std::move(Entry));
  Func.Blocks.push_back(std::move(Cold));
  Func.Blocks.push_back(std::move(Pad));

  const HighFunc High = MedToHighConverter().convert(Func, Arch::X64);
  // The part returns whether the selector the pad delivered is 1.
  std::function<bool(const HighExpr &)> ReadsSelector = [&](const HighExpr &E) {
    if (E.Kind == ExprKind::Var && E.Var.Kind == MedVar::EHSelector)
      return true;
    bool Reads = false;
    E.forEachChildExpr([&](const ExprPtr &Child) {
      Reads = Reads || (Child && ReadsSelector(*Child));
    });
    return Reads;
  };
  bool Found = false;
  walkStmts(High.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Return && S.RetVal && ReadsSelector(*S.RetVal))
      Found = true;
  });
  EXPECT_TRUE(Found);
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

/// The LLVM C of \p Body as a whole unit built for \p Target in \p Format
/// that names what it leaves out, or with \p LeavesOut false one that keeps
/// every definition.
Printed print(const std::string &Body, Arch Target = Arch::X64,
              BinaryFormat Format = BinaryFormat::ELF, bool LeavesOut = true) {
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
  Options.TheArch = Target;
  Options.Format = Format;
  if (LeavesOut)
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

TEST(ItaniumSourceEH, ADefinitionWhosePadsDidNotLowerIsLeftOut) {
  // The lifter marks a function whose call-site table names landing pads it
  // could not lower: its body keeps no handler, so its C would let every
  // exception pass. The unit leaves it out and says why.
  const Printed Unit = print(R"ir(
define i32 @f(i32 %a) "neverd.itanium.unlowered" {
  %r = call i32 @may_throw(i32 %a)
  ret i32 %r
}
)ir");
  ASSERT_EQ(Unit.Refused.size(), 1u) << Unit.Source;
  EXPECT_EQ(Unit.Refused.front().Name, "f");
  EXPECT_EQ(Unit.Refused.front().Reason,
            "C++ exception flow has no C form: its landing pads did not lower");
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

TEST(ItaniumSourceEH, PadsOfATargetWithNoTrampolineSayWhyTheyStayReadable) {
  // i386 Mach-O has no neverd_eh_invoke: a unit that names what it leaves
  // out leaves the function out, another keeps its readable form,
  // analysis-only with the reason.
  const std::string Body = catchingFunction("cleanup catch ptr @_ZTIi", kTypes);
  Printed Unit = print(Body, Arch::X86, BinaryFormat::MachO);
  ASSERT_EQ(Unit.Refused.size(), 1u) << Unit.Source;
  EXPECT_NE(Unit.Refused.front().Reason.find(
                "implements no neverd_eh_invoke for x86 Mach-O"),
            std::string::npos)
      << Unit.Refused.front().Reason;
  EXPECT_TRUE(Unit.Support.empty()) << Unit.Source;
  Unit = print(Body, Arch::X86, BinaryFormat::MachO, /*LeavesOut=*/false);
  EXPECT_NE(Unit.Source.find("neverd.analysis-only: recovered C++ exception "
                             "flow as readable C; C++ exception flow has no C "
                             "form: the support library implements no "
                             "neverd_eh_invoke for x86 Mach-O"),
            std::string::npos)
      << Unit.Source;
  EXPECT_EQ(Unit.Source.find("neverd_eh_invoke("), std::string::npos)
      << Unit.Source;
  EXPECT_TRUE(Unit.Support.empty()) << Unit.Source;
  // MinGW-w64's x64 C++ reaches __gxx_personality_v0's rules through SEH,
  // and its pads lower through the MinGW trampoline; its ELF spelling names
  // an unwinder no ELF image has.
  std::string Seh = Body;
  for (size_t At = Seh.find("@__gxx_personality_v0"); At != std::string::npos;
       At = Seh.find("@__gxx_personality_v0", At))
    Seh.replace(At, std::strlen("@__gxx_personality_v0"),
                "@__gxx_personality_seh0");
  Seh = "declare i32 @__gxx_personality_seh0(...)\n" + Seh;
  Unit = print(Seh, Arch::X64, BinaryFormat::COFF);
  EXPECT_TRUE(Unit.Refused.empty()) << Unit.Source;
  EXPECT_NE(Unit.Source.find("neverd_eh_invoke("), std::string::npos)
      << Unit.Source;
  EXPECT_EQ(Unit.Support,
            (std::set<std::string>{"neverd_eh.h", "neverd_eh_itanium.cpp",
                                   "neverd_eh_mingw_x86_64.S"}));
  Unit = print(Seh, Arch::X64, BinaryFormat::ELF);
  ASSERT_EQ(Unit.Refused.size(), 1u) << Unit.Source;
  EXPECT_NE(Unit.Refused.front().Reason.find(
                "Windows SEH-based unwinding on x86_64 ELF"),
            std::string::npos)
      << Unit.Refused.front().Reason;
}

TEST(ItaniumSourceEH, ARMPadsResumeThroughTheSupportLibrary) {
  // ARM's EHABI resumes from the frame the unwinder entered the pad in: the
  // C's resume goes through neverd_eh_resume, a C++ cleanup's
  // __cxa_end_cleanup through neverd_eh_end_cleanup.
  std::string Body = catchingFunction("cleanup catch ptr @_ZTIi", kTypes);
  Printed Unit = print(Body, Arch::ARM, BinaryFormat::ELF);
  EXPECT_TRUE(Unit.Refused.empty()) << Unit.Source;
  EXPECT_NE(Unit.Source.find("neverd_eh_resume("), std::string::npos)
      << Unit.Source;
  EXPECT_EQ(Unit.Source.find("_Unwind_Resume("), std::string::npos)
      << Unit.Source;
  EXPECT_EQ(Unit.Support,
            (std::set<std::string>{"neverd_eh.h", "neverd_eh_arm.S",
                                   "neverd_eh_itanium.cpp"}));
}

TEST(ItaniumSourceEH, ACatchOfATypeTheTableLacksLeavesTheFunctionOut) {
  const Printed Unit = print(catchingFunction("catch ptr @_ZTId", kTypes));
  ASSERT_EQ(Unit.Refused.size(), 1u) << Unit.Source;
  EXPECT_NE(Unit.Refused.front().Reason.find("no type entry"),
            std::string::npos)
      << Unit.Refused.front().Reason;
}

TEST(ItaniumSourceEH, DmdSearchPreservesEnclosingHandlersAndCleanupOrder) {
  ExceptionFunction EH;
  EH.CodeRange = {0x1000, 0x1100};
  EH.Personality = ExceptionPersonality::DmdPersonalityV0;
  auto &Table = EH.Itanium.emplace();
  Table.CallSites = {
      {{0x1008, 0x10f0}, 0, std::nullopt},      {{0x1010, 0x1080}, 0x1080, 0},
      {{0x1010, 0x1060}, 0x1060, std::nullopt}, {{0x1010, 0x1030}, 0x1030, 2},
      {{0x1040, 0x1050}, 0x1050, std::nullopt}, {{0x1090, 0x10a0}, 0x10a0, 2}};
  Table.TypeTable = {{1, 0x2000, 0, "_D5proof5Alpha7__ClassZ"},
                     {2, 0x2100, 0, "_D5proof4Beta7__ClassZ"}};
  Table.Actions = {{0, 1, std::nullopt}, {2, 2, 0}};
  std::string Why;
  const auto Plan = DmdCallSites::read(EH, Why);
  ASSERT_TRUE(Plan) << Why;
  EXPECT_FALSE(Plan->scopeAt(0x1007));
  EXPECT_EQ(Plan->scopeAt(0x1008), 0u);
  EXPECT_EQ(Plan->scopeAt(0x1010), 3u);
  EXPECT_EQ(Plan->scopeAt(0x1030), 2u);
  EXPECT_EQ(Plan->scopeAt(0x1042), 4u);
  EXPECT_EQ(Plan->scopeAt(0x1060), 1u);
  EXPECT_EQ(Plan->scopeAt(0x1080), 0u);
  EXPECT_EQ(Plan->scopeAt(0x1092), 5u);
  EXPECT_FALSE(Plan->scopeAt(0x10f0));
  ASSERT_EQ(Plan->Scopes.size(), 6u);
  EXPECT_EQ(Plan->Scopes[1].Last, 4u);
  EXPECT_EQ(Plan->Scopes[2].Last, 4u);
  EXPECT_EQ(Plan->Scopes[3].Filters, (std::vector<unsigned>{2, 1}));
  EXPECT_EQ(Plan->Scopes[3].Destinations, (std::vector<unsigned>{3, 2}));
  EXPECT_EQ(Plan->Scopes[4].Destinations, (std::vector<unsigned>{4}));
  EXPECT_EQ(Plan->Scopes[5].Destinations, (std::vector<unsigned>{5}));

  auto Rejects = [&](auto Change) {
    ExceptionFunction Bad = EH;
    Change(*Bad.Itanium);
    std::string Reason;
    EXPECT_FALSE(DmdCallSites::read(Bad, Reason));
    EXPECT_FALSE(Reason.empty());
  };
  Rejects([](auto &T) { T.CallSites[3].GuardedRange.End = 0x1061; });
  Rejects([](auto &T) {
    T.CallSites[2].GuardedRange = T.CallSites[1].GuardedRange;
  });
  Rejects([](auto &T) { T.CallSites[0].FirstActionOffset = 0; });
  Rejects([](auto &T) { T.CallSites[2].LandingPadVA = 0; });
  Rejects([](auto &T) { T.CallSites[3].LandingPadVA = 0x1100; });
  Rejects([](auto &T) { T.Actions[0].NextActionOffset = 2; });
  Rejects([](auto &T) { T.Actions[0].TypeFilter = 0; });
  Rejects([](auto &T) { T.Actions[0].TypeFilter = -1; });
  Rejects([](auto &T) { T.TypeTable[0].Index = 2; });
  Rejects([](auto &T) { T.TypeTable[1].TypeName = "_D5proof\n7__ClassZ"; });
  Rejects([](auto &T) { T.TypeTable[1].TypeInfoVA = 0; });
  Rejects([](auto &T) { T.TypeTable[0].IsCatchAll = true; });
  EH.Personality = ExceptionPersonality::GxxPersonalityV0;
  EXPECT_FALSE(DmdCallSites::read(EH, Why));
}

// --- Translated C that runs ------------------------------------------------

#if (defined(__x86_64__) || defined(__aarch64__)) &&                           \
    ((defined(__linux__) && defined(__GLIBCXX__)) ||                           \
     defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__))
#define NEVERD_ITANIUM_SOURCE_EH_RUNS 1
#else
constexpr const char *kUnsupportedItaniumHost =
    "requires x86-64 or arm64 on Linux with libstdc++ or on macOS";
#endif

/// The target the fixtures are built for in place of the host's, from the
/// environment: the Clang target triple NEVERD_TEST_EH_TARGET names, whose
/// programs lld links and the command NEVERD_TEST_EH_RUNNER names runs, as a
/// user-mode emulator (`qemu-aarch64 -L /usr/aarch64-linux-gnu` for
/// aarch64-linux-gnu on an x86-64 Linux host). Empty for the host's own.
std::string crossTarget() {
  const char *Target = std::getenv("NEVERD_TEST_EH_TARGET");
  return Target ? Target : "";
}

/// What else the compilers take to build for the crossTarget, from the
/// environment's NEVERD_TEST_EH_TARGET_FLAGS, as `-L` of a directory that
/// holds the target's C++ runtime where the system has none to link with.
std::vector<std::string> crossTargetFlags() {
  std::vector<std::string> Flags;
  if (const char *Text = std::getenv("NEVERD_TEST_EH_TARGET_FLAGS")) {
    llvm::SmallVector<llvm::StringRef, 4> Words;
    llvm::StringRef(Text).split(Words, ' ', -1, /*KeepEmpty=*/false);
    for (llvm::StringRef Word : Words)
      Flags.push_back(Word.str());
  }
  return Flags;
}

/// Whether the fixtures are built for i386, as the crossTarget, which an
/// x86-64 host runs itself and its g++ builds with -m32.
bool i386Target() {
  const std::string Target = crossTarget();
  for (const char *Prefix : {"i386", "i486", "i586", "i686"})
    if (llvm::StringRef(Target).starts_with(Prefix))
      return true;
  return false;
}

/// Whether the fixtures are built for 32-bit ARM, as the crossTarget
/// (`arm-linux-gnueabihf` under `qemu-arm`), whose unwinder is EHABI's.
bool arm32Target() {
  const std::string Target = crossTarget();
  const llvm::StringRef Triple(Target);
  return (Triple.starts_with("arm") && !Triple.starts_with("arm64")) ||
         Triple.starts_with("thumb");
}

/// Whether the fixtures are built for AArch64: the host, or the target
/// crossTarget names.
bool aarch64Target() {
  const std::string Target = crossTarget();
  if (!Target.empty())
    return llvm::StringRef(Target).starts_with("aarch64") ||
           llvm::StringRef(Target).starts_with("arm64");
#if defined(__aarch64__)
  return true;
#else
  return false;
#endif
}

/// The support files C that calls into the support library names for a
/// fixture built for this host's architecture. Translation checks its note
/// names them, among others such as the AArch64 result storage routine's, in
/// name order; Translation compiles on every host, as the fixtures it serves
/// run only where NEVERD_ITANIUM_SOURCE_EH_RUNS says.
llvm::ArrayRef<const char *> hostSupportFiles() {
  static constexpr const char *AArch64[] = {
      "neverd_eh.h", "neverd_eh_aarch64.S", "neverd_eh_itanium.cpp"};
  static constexpr const char *X86_64[] = {
      "neverd_eh.h", "neverd_eh_itanium.cpp", "neverd_eh_x86_64.S"};
  static constexpr const char *I386[] = {"neverd_eh.h", "neverd_eh_i386.S",
                                         "neverd_eh_itanium.cpp"};
  static constexpr const char *Arm32[] = {"neverd_eh.h", "neverd_eh_arm.S",
                                          "neverd_eh_itanium.cpp"};
  static constexpr const char *MinGW[] = {
      "neverd_eh.h", "neverd_eh_itanium.cpp", "neverd_eh_mingw_x86_64.S"};
  if (i386Target())
    return I386;
  if (arm32Target())
    return Arm32;
  if (llvm::StringRef(crossTarget()).contains("mingw"))
    return MinGW;
  return aarch64Target() ? llvm::ArrayRef<const char *>(AArch64)
                         : llvm::ArrayRef<const char *>(X86_64);
}

/// Whether \p Translated has a support note that names the files in name
/// order, the host's exception support files among them.
testing::AssertionResult namesHostSupport(llvm::StringRef Translated) {
  constexpr llvm::StringLiteral Note("/* neverd.support: ");
  const size_t At = Translated.find(Note);
  if (At == llvm::StringRef::npos)
    return testing::AssertionFailure() << "no support note";
  llvm::StringRef Files = Translated.substr(At + Note.size());
  Files = Files.take_until([](char Ch) { return Ch == '('; }).trim();
  llvm::SmallVector<llvm::StringRef, 8> Names;
  Files.split(Names, ' ', -1, /*KeepEmpty=*/false);
  if (!std::is_sorted(Names.begin(), Names.end()))
    return testing::AssertionFailure() << "files out of order: " << Files.str();
  for (const char *Needed : hostSupportFiles())
    if (llvm::find(Names, llvm::StringRef(Needed)) == Names.end())
      return testing::AssertionFailure()
             << "no " << Needed << " in: " << Files.str();
  return testing::AssertionSuccess();
}

/// The support sources the CLI wrote for this unit. Headers are included
/// by the sources that use them.
std::vector<std::string> unitSupportSources(const std::string &Unit,
                                            const std::string &Support) {
  std::vector<std::string> Sources;
  for (const std::string &File : sdk::supportNoteFiles(Unit))
    if (llvm::sys::path::extension(File) != ".h")
      Sources.push_back(Support + "/" + File);
  return Sources;
}

#ifdef NEVERD_ITANIUM_SOURCE_EH_RUNS
#if defined(__APPLE__)
constexpr const char *HostCxxLibrary = "-lc++";
#else
constexpr const char *HostCxxLibrary = "-lstdc++";
#endif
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

/// The links a C++ fixture's translated program tries, each after
/// translating the image's functions the one before found undefined.
constexpr unsigned kMaxTranslatedLinkRounds = 8;

/// A scratch directory removed with its files.
struct Scratch {
  llvm::SmallString<128> Path;
  Scratch() {
    if (llvm::sys::fs::createUniqueDirectory("neverd-itanium-source-eh", Path))
      Path.clear();
  }
  ~Scratch() {
    // NEVERD_TEST_EH_KEEP keeps the files for a reader of a failure.
    if (std::getenv("NEVERD_TEST_EH_KEEP"))
      llvm::errs() << "kept " << Path << "\n";
    else if (!Path.empty())
      (void)llvm::sys::fs::remove_directories(Path);
  }
  std::string file(llvm::StringRef Name) const {
    llvm::SmallString<128> File(Path);
    llvm::sys::path::append(File, Name);
    return File.str().str();
  }
};

/// A program the fixtures build in \p Dir: a Windows target's linker names
/// its executables with `.exe` (x86_64-w64-mingw32 under Wine).
std::string programFile(const Scratch &Dir, const std::string &Stem) {
  const std::string Target = crossTarget();
  const llvm::StringRef Triple(Target);
  return Dir.file(Stem + (Triple.contains("mingw") || Triple.contains("windows")
                              ? ".exe"
                              : ""));
}

bool writeFile(const std::string &Path, llvm::StringRef Text) {
  std::error_code EC;
  llvm::raw_fd_ostream OS(Path, EC);
  if (EC)
    return false;
  OS << Text;
  return true;
}

/// Runs \p Program with \p Args; its exit status, with what it printed in
/// \p Output. For a crossTarget, the test's Clang builds for it, and a
/// program of the scratch directory runs under its runner.
int run(llvm::StringRef Program, std::vector<std::string> Args,
        const Scratch &Dir, std::string &Output) {
  const std::string Captured = Dir.file("output.txt");
  (void)llvm::sys::fs::remove(Captured);
  std::vector<std::string> Runner;
  if (const std::string Target = crossTarget(); !Target.empty()) {
    if (Program == llvm::StringRef(NEVERD_TEST_CLANG)) {
      std::vector<std::string> Prefix{"--target=" + Target, "-fuse-ld=lld",
                                      "-Wno-unused-command-line-argument"};
      for (std::string &Flag : crossTargetFlags())
        Prefix.push_back(std::move(Flag));
      Args.insert(Args.begin(), Prefix.begin(), Prefix.end());
    } else if (const char *Command = std::getenv("NEVERD_TEST_EH_RUNNER");
               Command && Program.starts_with(Dir.Path.str())) {
      llvm::SmallVector<llvm::StringRef, 4> Words;
      llvm::StringRef(Command).split(Words, ' ', -1, /*KeepEmpty=*/false);
      for (llvm::StringRef Word : Words)
        Runner.push_back(Word.str());
    }
  }
  std::vector<llvm::StringRef> Argv;
  for (const std::string &Word : Runner)
    Argv.push_back(Word);
  Argv.push_back(Program);
  for (const std::string &Arg : Args)
    Argv.push_back(Arg);
  std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, llvm::StringRef(Captured), llvm::StringRef(Captured)};
  std::string Error;
  const int Status = llvm::sys::ExecuteAndWait(
      Runner.empty() ? Program : llvm::StringRef(Runner.front()), Argv,
      std::nullopt, Redirects, 240, 0, &Error);
  Output = Error;
  if (auto Buffer = llvm::MemoryBuffer::getFile(Captured))
    Output += (*Buffer)->getBuffer().str();
  // A Windows program writes its lines in text mode, ending in CR LF.
  if (const std::string Target = crossTarget();
      llvm::StringRef(Target).contains("mingw") ||
      llvm::StringRef(Target).contains("windows")) {
    std::string Lines;
    for (size_t I = 0; I < Output.size(); ++I)
      if (Output[I] != '\r' || I + 1 == Output.size() || Output[I + 1] != '\n')
        Lines += Output[I];
    Output = std::move(Lines);
  }
  return Status;
}

/// \p Source without its comments: the exception flow must be code.
std::string withoutComments(const std::string &Source) {
  return std::regex_replace(
      std::regex_replace(Source, std::regex(R"(/\*[\s\S]*?\*/)"), " "),
      std::regex(R"(//[^\n]*)"), "");
}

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

/// The symbol a C name has in this host's objects: Mach-O's begins with an
/// underscore.
[[maybe_unused]] std::string symbolOf(const std::string &CName) {
#if defined(__APPLE__)
  return "_" + CName;
#else
  return CName;
#endif
}

/// The translated part of a program: the C of some of an image's functions,
/// each compiled with its comments left out as C11, with the local functions
/// their C calls, which no other object can name (`__clang_call_terminate`, a
/// crate's instance of generic drop glue), and the original loaded image
/// storage LLVM C reads.
class Translation {
public:
  Translation(std::string Clang, std::string Original, bool LLVMC,
              const char *Level, const Scratch &Dir, std::string Support)
      : Clang(std::move(Clang)), Original(std::move(Original)), LLVMC(LLVMC),
        Level(Level), Dir(Dir), Support(std::move(Support)),
        Symbols(imageFunctions(this->Original)) {}

  /// Translates each of \p Functions, by name. When \p Bridged, the C of
  /// each calls through the support routine and names the support files,
  /// which the CLI writes into the support directory.
  void add(const std::vector<std::string> &Functions, bool Bridged) {
    for (const std::string &Function : Functions) {
      ASSERT_TRUE(Symbols.count(symbolOf(Function))) << Function;
      Chosen.insert(symbolOf(Function));
      translate(Function, /*Asked=*/true, Bridged);
      if (testing::Test::HasFatalFailure())
        return;
    }
  }

  /// Translates each function of the image that \p LinkOutput, a link's
  /// diagnostics, reports undefined: an inline function only the translated
  /// code called, which the rest of the program no longer emits. Whether it
  /// found one.
  bool addUndefined(const std::string &LinkOutput) {
    // GNU ld's `undefined reference to `sym'` and lld's `undefined symbol:
    // sym`, the symbols left mangled, and ld64's `"sym", referenced from:`,
    // which spells a C++ symbol as __cxa_demangle does without its Mach-O
    // underscore: the Clang driver asks it to, with no option to stop it.
    static const std::regex Undefined(
        "undefined reference to `([^']+)'|\"([^\"]+)\", referenced from:|"
        "undefined symbol: ([^\\s]+)");
    if (Spellings.empty())
      for (const auto &[Symbol, Function] : Symbols)
        if (llvm::StringRef(Symbol).starts_with("__Z"))
          Spellings.emplace(llvm::demangle(Symbol.substr(1)), Symbol);
    bool Found = false;
    for (std::sregex_iterator
             It(LinkOutput.begin(), LinkOutput.end(), Undefined),
         End;
         It != End; ++It) {
      const std::string Reported = (*It)[1].matched   ? (*It)[1]
                                   : (*It)[2].matched ? (*It)[2]
                                                      : (*It)[3];
      // The variants of a constructor or destructor share one spelling.
      std::vector<std::string> Named;
      if (Symbols.count(Reported))
        Named.push_back(Reported);
      const auto Spelled = Spellings.equal_range(Reported);
      for (auto Variant = Spelled.first; Variant != Spelled.second; ++Variant)
        Named.push_back(Variant->second);
      for (const std::string &Symbol : Named) {
        if (!Chosen.insert(Symbol).second)
          continue;
        translate(Symbol, /*Asked=*/false, false);
        if (testing::Test::HasFatalFailure())
          return false;
        Found = true;
      }
    }
    return Found;
  }

  /// The C units the CLI wrote, in the order it wrote them.
  const std::vector<std::string> &units() const { return Units; }

  /// The support sources requested by all units translated in this view.
  const std::set<std::string> &supportSources() const { return SupportSources; }

  /// The objects the link needs: those of the C, and those of the image
  /// storage it reads, from the original's segments, with the image's own
  /// addresses in it relocated to it by a constructor, as its provider owes
  /// (OriginalImageStorage.h).
  std::vector<std::string> objects() {
    std::vector<std::string> Result = Objects;
    std::string Output;
    for (const auto &[Name, Extent] : Images) {
      auto Bytes = originalImageBytes(Original, Extent.first, Extent.second);
      EXPECT_TRUE(Bytes.has_value()) << Name;
      if (!Bytes)
        continue;
      const auto Pointers =
          originalImagePointers(Original, Extent.first, Extent.second, *Bytes);
      // The fixtures are position independent: their loader's records name
      // every address the storage holds.
      EXPECT_TRUE(Pointers.has_value()) << Name;
      if (Pointers) {
        // The code slots the units name, by their offset in the storage.
        std::map<uint64_t, std::string> Functions;
        for (const auto &[Slot, Symbol] : CodeSlots)
          if (Slot >= Extent.first && Slot - Extent.first < Extent.second)
            Functions[Slot - Extent.first] = Symbol;
        const std::string Relocation = Dir.file(Name + "_relocate.c");
        EXPECT_TRUE(writeFile(
            Relocation,
            originalImageRelocation(Name, *Pointers, Functions,
                                    originalImagePointerBytes(Original))));
        const std::string RelocationObject = Dir.file(Name + "_relocate.o");
        EXPECT_EQ(
            run(Clang, {"-c", Relocation, "-o", RelocationObject}, Dir, Output),
            0)
            << Output;
        Result.push_back(RelocationObject);
      }
      const std::string Raw = Dir.file(Name + ".bin");
      EXPECT_TRUE(writeFile(Raw, *Bytes));
      const std::string Assembly = Dir.file(Name + "_image.S");
      // Writable, as the constructor stores into it.
#if defined(__APPLE__)
      const std::string Section = "__DATA,__data", Label = "_" + Name;
#else
      const std::string Section = ".data", Label = Name;
#endif
      EXPECT_TRUE(writeFile(Assembly, ".section " + Section + "\n.globl " +
                                          Label + "\n.p2align 4\n" + Label +
                                          ":\n.incbin \"" + Raw + "\"\n"));
      const std::string Object = Dir.file(Name + "_image.o");
      EXPECT_EQ(run(Clang, {"-c", Assembly, "-o", Object}, Dir, Output), 0)
          << Output;
      Result.push_back(Object);
    }
    return Result;
  }

private:
  void translate(const std::string &Function, bool Asked, bool Bridged) {
    SCOPED_TRACE(Function);
    const std::string Stem = "f" + std::to_string(Count++);
    const std::string C = Dir.file(Stem + ".c");
    Units.push_back(C);
    // A function of the image's own is named by its address: two of them
    // can have one name.
    std::vector<std::string> Decompile{
        "decompile", "--func",
        Asked ? Function : "0x" + llvm::utohexstr(Symbols.at(Function).Address),
        "--support-dir", Support};
    if (LLVMC)
      Decompile.push_back("--llvm");
    Decompile.insert(Decompile.end(), {"--language=c", "-o", C, Original});
    std::string Output;
    ASSERT_EQ(run(NEVERD_BINARY, Decompile, Dir, Output), 0) << Output;
    auto Text = llvm::MemoryBuffer::getFile(C);
    ASSERT_TRUE(static_cast<bool>(Text));
    const std::string Translated = (*Text)->getBuffer().str();
    for (const std::string &File : unitSupportSources(Translated, Support))
      SupportSources.insert(File);
    // C++ and Rust functions take the C calling convention their callers
    // use: no wrapper is needed, and the unit says none.
    EXPECT_EQ(Translated.find("neverd.callable"), std::string::npos)
        << Translated;
    if (Asked && Bridged) {
      EXPECT_TRUE(llvm::StringRef(Translated).contains("neverd_eh_invoke("))
          << Translated;
      EXPECT_TRUE(namesHostSupport(Translated)) << Translated;
    }
    static const std::regex Label(R"re(__asm__\("([^"]+)"\))re");
    static const std::regex Storage(
        R"re(/\* neverd\.image: 0x([0-9A-Fa-f]+) \(original loaded image storage\) \*/\s*(?:_Alignas\(\d+\)\s*)?extern uint8_t (\w+)\[(\d+)\])re");
    std::vector<std::string> Locals;
    for (std::sregex_iterator It(Translated.begin(), Translated.end(), Label),
         End;
         It != End; ++It) {
      const std::string Symbol = (*It)[1];
      auto Found = Symbols.find(Symbol);
      if (Found != Symbols.end() && Found->second.Local &&
          Chosen.insert(Symbol).second)
        Locals.push_back(Symbol);
    }
    // The functions the code slots of the objects it hands out hold, which
    // the storage's provider stores there, the program's own copies: local
    // ones are translated too.
    std::map<uint64_t, std::string> Named;
    originalImageCodeSlots(Translated, Named);
    for (const auto &[Slot, Symbol] : Named) {
      CodeSlots[Slot] = Symbol;
      auto Found = Symbols.find(Symbol);
      if (Found != Symbols.end() && Found->second.Local &&
          Chosen.insert(Symbol).second)
        Locals.push_back(Symbol);
    }
    for (std::sregex_iterator It(Translated.begin(), Translated.end(), Storage),
         End;
         It != End; ++It) {
      const uint64_t Base = std::stoull((*It)[1].str(), nullptr, 16);
      // Both views name it as its provider defines it, whatever object
      // starts at its base (a position-independent image's header at 0).
      EXPECT_EQ((*It)[2].str(), "unk_" + llvm::utohexstr(Base)) << Translated;
      Images[(*It)[2]] = {Base, std::stoull((*It)[3].str())};
    }
    const std::string Stripped = Dir.file(Stem + "_code.c");
    ASSERT_TRUE(writeFile(Stripped, withoutComments(Translated)));
    const std::string Object = Dir.file(Stem + ".o");
    ASSERT_EQ(run(Clang,
                  {"-std=c11", Level, "-funwind-tables", "-fno-strict-aliasing",
                   "-c", Stripped, "-o", Object},
                  Dir, Output),
              0)
        << Output << Translated;
    Objects.push_back(Object);
    for (const std::string &Local : Locals) {
      translate(Local, /*Asked=*/false, false);
      if (testing::Test::HasFatalFailure())
        return;
    }
  }

  const std::string Clang, Original;
  const bool LLVMC;
  const char *Level;
  const Scratch &Dir;
  const std::string Support;
  const std::map<std::string, ImageFunction> Symbols;
  /// The image's C++ symbols by how ld64 reports them.
  std::multimap<std::string, std::string> Spellings;
  std::set<std::string> Chosen;
  std::map<std::string, std::pair<uint64_t, uint64_t>> Images;
  /// The functions the units say code slots of the storage hold, by slot.
  std::map<uint64_t, std::string> CodeSlots;
  std::set<std::string> SupportSources;
  std::vector<std::string> Objects;
  std::vector<std::string> Units;
  unsigned Count = 0;
};

/// What a translated program that ran otherwise than the original leaves in
/// the log of a host the test cannot be rerun on: the command that linked
/// it, the C of each unit as the CLI wrote it, and, where the host has
/// lldb, the backtrace of a run of it with \p Args that faults.
std::string
mismatchReport(const Translation &Translated, llvm::StringRef Linker,
               const std::vector<std::string> &Link, const std::string &Program,
               const std::vector<std::string> &Args, const Scratch &Dir) {
  std::string Report = "linked by: " + Linker.str();
  for (const std::string &Arg : Link)
    Report += " " + Arg;
  Report += "\n";
  for (const std::string &Unit : Translated.units())
    if (auto Text = llvm::MemoryBuffer::getFile(Unit))
      Report += "=== " + Unit + "\n" + (*Text)->getBuffer().str() + "\n";
  // A cross target's program runs under its runner, not the host's lldb.
  if (auto Debugger = llvm::sys::findProgramByName("lldb");
      Debugger && crossTarget().empty()) {
    std::vector<std::string> Debug{
        "--batch", "-o",   "run", "-k",   "thread backtrace all",
        "-k",      "quit", "--",  Program};
    Debug.insert(Debug.end(), Args.begin(), Args.end());
    std::string Trace;
    (void)run(*Debugger, Debug, Dir, Trace);
    Report += "=== lldb\n" + Trace;
  }
  return Report;
}

/// The C++ compiler a fixture is built with: the host Clang, or the host's
/// GNU C++ compiler, whose tables and code are not Clang's (a noexcept
/// function's call-site table is empty, and a throw's path is a `.cold` part).
enum class CxxCompiler { Clang, Gnu };

/// A C++ program part of which is translated: \p Source, built with
/// NEVERD_TRANSLATED defined, declares \p Functions only.
struct CxxFixture {
  const char *Source = nullptr;
  std::vector<std::string> Functions;
  /// What the original prints in the first of \p Runs, exiting 0.
  std::string Expected;
  /// The argument lists the program runs with.
  std::vector<std::vector<std::string>> Runs = {{}};
  CxxCompiler Compiler = CxxCompiler::Clang;
  /// More options for each build of the fixture, as `-pthread`.
  std::vector<std::string> Flags;
  /// Whether each of \p Functions calls through the support routine.
  bool Bridged = true;
};

/// Builds \p F's fixture at -O0 and -O2, translates its functions to LLVM C
/// and to HighC with their closure (Translation), and runs, for each
/// argument list, the program built from that C, the support library the
/// CLI writes and the rest of the fixture: it must print what the original
/// prints and end as it ends.
void expectTranslatedRunsAsOriginal(const CxxFixture &F) {
#ifndef NEVERD_ITANIUM_SOURCE_EH_RUNS
  GTEST_SKIP() << kUnsupportedItaniumHost;
#else
  const std::string Clang = NEVERD_TEST_CLANG;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang))
    GTEST_SKIP() << "no host clang";
  std::string Compiler = Clang;
  std::vector<std::string> Driver{"--driver-mode=g++"};
  if (F.Compiler == CxxCompiler::Gnu) {
#if defined(__APPLE__)
    GTEST_SKIP() << "g++ is Apple's clang on macOS";
#endif
    // An x86-64 host's g++ builds for i386 too.
#if defined(__x86_64__)
    const bool Biarch = i386Target();
#else
    const bool Biarch = false;
#endif
    if (!crossTarget().empty() && !Biarch)
      GTEST_SKIP() << "g++ builds for the host";
    auto Gxx = llvm::sys::findProgramByName("g++");
    if (!Gxx)
      GTEST_SKIP() << "no host g++";
    Compiler = *Gxx;
    Driver.clear();
    if (Biarch) {
      Driver.push_back("-m32");
      for (std::string &Flag : crossTargetFlags())
        Driver.push_back(std::move(Flag));
    }
  }
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  // The support library is the copy the CLI writes beside the C.
  const std::string Support = Dir.file("support");
  const std::string Source = Dir.file("fixture.cpp");
  ASSERT_TRUE(writeFile(Source, F.Source));
  for (const char *Level : {"-O0", "-O2"})
    for (const bool LLVMC : {true, false}) {
      SCOPED_TRACE(Level);
      SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
      std::string Output;
      const std::string Original = programFile(Dir, "original");
      std::vector<std::string> Build = Driver;
      Build.insert(Build.end(), {"-std=c++17", Level, "-g"});
      Build.insert(Build.end(), F.Flags.begin(), F.Flags.end());
      Build.insert(Build.end(), {Source, "-o", Original});
      ASSERT_EQ(run(Compiler, Build, Dir, Output), 0) << Output;
      // What the original prints and how it ends, run by run.
      std::vector<std::pair<int, std::string>> Want;
      for (const auto &Args : F.Runs) {
        std::string Printed;
        const int Status = run(Original, Args, Dir, Printed);
        Want.emplace_back(Status, Printed);
      }
      ASSERT_EQ(Want.front().first, 0) << Want.front().second;
      ASSERT_EQ(Want.front().second, F.Expected);

      Translation Translated(Clang, Original, LLVMC, Level, Dir, Support);
      Translated.add(F.Functions, F.Bridged);
      if (testing::Test::HasFatalFailure())
        return;
      // An inline function only the translated functions called is one the
      // rest of the fixture no longer emits: it is translated too.
      const std::string Program = programFile(Dir, "translated");
      int Linked = -1;
      std::vector<std::string> Link;
      for (unsigned Round = 0; Round < kMaxTranslatedLinkRounds && Linked != 0;
           ++Round) {
        Link = Driver;
        Link.insert(Link.end(), {"-std=c++17", Level, "-DNEVERD_TRANSLATED"});
#if !defined(__APPLE__)
        Link.push_back("-Wl,--no-demangle");
#endif
        Link.insert(Link.end(), F.Flags.begin(), F.Flags.end());
        Link.insert(Link.end(), {"-I", Support, Source});
        for (const std::string &Object : Translated.objects())
          Link.push_back(Object);
        for (const std::string &File : Translated.supportSources())
          Link.push_back(File);
        Link.insert(Link.end(), {"-o", Program});
        Linked = run(Compiler, Link, Dir, Output);
        if (Linked != 0 && !Translated.addUndefined(Output))
          break;
        if (testing::Test::HasFatalFailure())
          return;
      }
      ASSERT_EQ(Linked, 0) << Output;
      bool Reported = false;
      for (size_t I = 0; I < F.Runs.size(); ++I) {
        SCOPED_TRACE("run " + std::to_string(I));
        std::string Actual;
        const int Status = run(Program, F.Runs[I], Dir, Actual);
        EXPECT_EQ(Status, Want[I].first) << Actual;
        EXPECT_EQ(Actual, Want[I].second);
        if ((Status != Want[I].first || Actual != Want[I].second) &&
            !Reported) {
          Reported = true;
          ADD_FAILURE() << mismatchReport(Translated, Compiler, Link, Program,
                                          F.Runs[I], Dir);
        }
      }
    }
#endif
}

TEST(ItaniumSourceEH, DmdNestedCatchesAndCleanupsUseTheOriginalRuntime) {
#if defined(__x86_64__) && defined(__linux__)
  if (!crossTarget().empty())
    GTEST_SKIP() << "requires the native x86-64 ELF D runtime";
  auto Dmd = llvm::sys::findProgramByName("dmd");
  const std::string Clang = NEVERD_TEST_CLANG;
  if (!Dmd || Clang.empty() || !llvm::sys::fs::can_execute(Clang))
    GTEST_SKIP() << "requires dmd and clang";
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Source = Dir.file("dmdscope.d");
  // The second build declares the function only. No copy of its original
  // body can satisfy the link or run in place of the translated C.
  ASSERT_TRUE(writeFile(Source, R"d(
module dmdscope;
import core.stdc.stdio : printf;
class Base : Exception { this() { super("base"); } }
class Child : Base { this() { super(); } }
class Other : Exception { this() { super("other"); } }
__gshared int order;
extern(C) void mark(int step) { order = order * 10 + step; }
extern(C) int attempt(int n) {
    mark(1);
    if (n == 1) throw new Child();
    if (n == 2) throw new Base();
    if (n == 3) throw new Other();
    return 70 + n;
}
version (Translated) {
    extern(C) int dispatch(int n);
} else {
    extern(C) int dispatch(int n) {
        try {
            scope(exit) mark(2);
            try { return attempt(n); }
            catch (Child e) { mark(3); return -10; }
        } catch (Base e) { mark(4); return -20; }
    }
}
void main() {
    foreach (n; 0 .. 5) {
        order = 0;
        int result = -99;
        try { result = dispatch(n); }
        catch (Throwable e) { mark(9); }
        printf("%d %d\n", result, order);
    }
}
)d"));
  const std::string Original = Dir.file("original");
  const std::string Host = Dir.file("host.o");
  std::string Output, Expected;
  ASSERT_EQ(run(*Dmd, {"-m64", "-of=" + Original, Source}, Dir, Output), 0)
      << Output;
  ASSERT_EQ(run(Original, {}, Dir, Expected), 0) << Expected;
  ASSERT_EQ(Expected, "70 12\n-10 132\n-20 124\n-99 129\n74 12\n");
  ASSERT_EQ(run(*Dmd,
                {"-m64", "-c", "-version=Translated", "-of=" + Host, Source},
                Dir, Output),
            0)
      << Output;
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    const std::string Stem = LLVM ? "llvm" : "high";
    const auto C = Dir.file(Stem + ".c");
    const auto Object = Dir.file(Stem + ".o");
    const auto Program = Dir.file(Stem);
    std::vector<std::string> Args{
        "decompile", "--language=c", "--no-debug", "--func=dispatch", "-o",
        C,           Original};
    if (LLVM)
      Args.push_back("--llvm");
    ASSERT_EQ(run(NEVERD_BINARY, Args, Dir, Output), 0) << Output;
    auto Text = llvm::MemoryBuffer::getFile(C);
    ASSERT_TRUE(static_cast<bool>(Text));
    EXPECT_FALSE((*Text)->getBuffer().contains("neverd.analysis-only"));
    EXPECT_TRUE((*Text)->getBuffer().contains("__dmd_personality_v0"));
    ASSERT_EQ(run(Clang,
                  {"-O2", "-std=gnu11", "-fPIC", "-fno-strict-aliasing", "-c",
                   C, "-o", Object},
                  Dir, Output),
              0)
        << Output;
    ASSERT_EQ(run(*Dmd, {"-m64", "-of=" + Program, Host, Object}, Dir, Output),
              0)
        << Output;
    ASSERT_EQ(run(Program, {}, Dir, Output), 0) << Output;
    EXPECT_EQ(Output, Expected);
  }
#else
  GTEST_SKIP() << "requires the x86-64 ELF D runtime";
#endif
}

TEST(ItaniumSourceEH, TheScalarFixtureRunsAsTheOriginalDoes) {
  expectTranslatedRunsAsOriginal(
      {ScalarFixture,
       {"exception_demo"},
       "cleanup\nnormal = 0\ncleanup\ncaught 42\nexception = 42\n"});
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
      {BoundaryFixture,
       {"translated_inner", "translated_outer", "translated_throw"},
       "~probe 1 uncaught=1\n~probe 2 uncaught=1\ncaught 5 uncaught=0\n"
       "outer = 6\n~probe 3 uncaught=1\nnative caught 42 uncaught=0\n"});
}

/// Catches by type: a reference to a base the thrown class derives from, a
/// value, a pointer and any exception, in order, and a copy of the base
/// sliced from what was thrown, with each copy and destruction; an exception
/// none of a frame's clauses takes passes on to the caller.
constexpr const char *CatchFixture = R"cpp(
#include <cstdio>

struct Base {
    int v;
    explicit Base(int v) : v(v) {}
    Base(const Base &o) : v(o.v) { std::printf("copy Base %d\n", v); }
    virtual ~Base() { std::printf("~Base %d\n", v); }
};
struct Derived : Base {
    explicit Derived(int v) : Base(v) {}
    Derived(const Derived &o) : Base(o) { std::puts("copy Derived"); }
    ~Derived() override { std::printf("~Derived %d\n", v); }
};
struct Other {};

extern "C" __attribute__((noinline)) void raise_kind(int kind) {
    switch (kind) {
    case 0:
        throw Derived(1);
    case 1:
        throw 7;
    case 2:
        throw Other();
    case 3:
        throw "text";
    case 4:
        throw 2.5;
    }
}

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) int classify(int kind) {
    try {
        raise_kind(kind);
        return -1;
    } catch (const Base &b) {
        std::printf("base %d\n", b.v);
        return 10 + b.v;
    } catch (int v) {
        std::printf("int %d\n", v);
        return 20 + v;
    } catch (const char *s) {
        std::printf("text %s\n", s);
        return 30;
    } catch (...) {
        std::puts("other");
        return 40;
    }
}

extern "C" __attribute__((noinline)) int by_value(int kind) {
    try {
        raise_kind(kind);
        return -1;
    } catch (Base b) {
        std::printf("copy caught %d\n", b.v);
        return b.v;
    }
}
#else
extern "C" int classify(int kind);
extern "C" int by_value(int kind);
#endif

int main() {
    for (int kind = 0; kind <= 5; ++kind)
        std::printf("classify(%d) = %d\n", kind, classify(kind));
    std::printf("by_value = %d\n", by_value(0));
    try {
        by_value(1);
    } catch (int v) {
        std::printf("main caught %d\n", v);
    }
}
)cpp";

TEST(ItaniumSourceEH, CatchesMatchAsTheOriginalDoes) {
  CxxFixture F;
  F.Source = CatchFixture;
  F.Functions = {"classify", "by_value"};
  F.Expected = "base 1\n"
               "~Derived 1\n"
               "~Base 1\n"
               "classify(0) = 11\n"
               "int 7\n"
               "classify(1) = 27\n"
               "other\n"
               "classify(2) = 40\n"
               "text text\n"
               "classify(3) = 30\n"
               "other\n"
               "classify(4) = 40\n"
               "classify(5) = -1\n"
               "copy Base 1\n"
               "copy caught 1\n"
               "~Base 1\n"
               "~Derived 1\n"
               "~Base 1\n"
               "by_value = 1\n"
               "main caught 7\n";
  F.Compiler = CxxCompiler::Clang;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

TEST(ItaniumSourceEH, CatchesMatchAsTheOriginalDoesWithGCC) {
  CxxFixture F;
  F.Source = CatchFixture;
  F.Functions = {"classify", "by_value"};
  F.Expected = "base 1\n"
               "~Derived 1\n"
               "~Base 1\n"
               "classify(0) = 11\n"
               "int 7\n"
               "classify(1) = 27\n"
               "other\n"
               "classify(2) = 40\n"
               "text text\n"
               "classify(3) = 30\n"
               "other\n"
               "classify(4) = 40\n"
               "classify(5) = -1\n"
               "copy Base 1\n"
               "copy caught 1\n"
               "~Base 1\n"
               "~Derived 1\n"
               "~Base 1\n"
               "by_value = 1\n"
               "main caught 7\n";
  F.Compiler = CxxCompiler::Gnu;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

/// Nested scopes in a loop with `continue` and `break`, and a constructor that
/// throws after its first member is built: each object built is destroyed
/// once, in order, on every way out.
constexpr const char *ScopeFixture = R"cpp(
#include <cstdio>

struct Noisy {
    int id;
    explicit Noisy(int id) : id(id) {
        if (id == 13)
            throw id;
        std::printf("+%d\n", id);
    }
    ~Noisy() { std::printf("-%d\n", id); }
};
struct Pair {
    Noisy a, b;
    explicit Pair(int x) : a(x), b(x + 10) {}
};

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) int loops(int n) {
    int total = 0;
    for (int i = 0; i < n; ++i) {
        Noisy outer(i);
        try {
            Noisy inner(100 + i);
            if (i == 1)
                continue;
            if (i == 3) {
                Pair p(3);
                total += 1000;
            }
            if (i == 4)
                break;
            total += i;
        } catch (int e) {
            std::printf("caught %d at %d\n", e, i);
            total += e;
        }
    }
    return total;
}
#else
extern "C" int loops(int n);
#endif

int main() { std::printf("loops = %d\n", loops(6)); }
)cpp";

TEST(ItaniumSourceEH, ScopesAndPartialConstructionCleanUpInOrder) {
  CxxFixture F;
  F.Source = ScopeFixture;
  F.Functions = {"loops"};
  F.Expected = "+0\n"
               "+100\n"
               "-100\n"
               "-0\n"
               "+1\n"
               "+101\n"
               "-101\n"
               "-1\n"
               "+2\n"
               "+102\n"
               "-102\n"
               "-2\n"
               "+3\n"
               "+103\n"
               "+3\n"
               "-3\n"
               "-103\n"
               "caught 13 at 3\n"
               "-3\n"
               "+4\n"
               "+104\n"
               "-104\n"
               "-4\n"
               "loops = 15\n";
  F.Compiler = CxxCompiler::Clang;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

// GCC at -O0 describes the frame from the CFA, and at -O2 moves the cleanups
// to a cold part with call-site rows of its own.
TEST(ItaniumSourceEH, ScopesAndPartialConstructionCleanUpInOrderWithGCC) {
  CxxFixture F;
  F.Source = ScopeFixture;
  F.Functions = {"loops"};
  F.Expected = "+0\n"
               "+100\n"
               "-100\n"
               "-0\n"
               "+1\n"
               "+101\n"
               "-101\n"
               "-1\n"
               "+2\n"
               "+102\n"
               "-102\n"
               "-2\n"
               "+3\n"
               "+103\n"
               "+3\n"
               "-3\n"
               "-103\n"
               "caught 13 at 3\n"
               "-3\n"
               "+4\n"
               "+104\n"
               "-104\n"
               "-4\n"
               "loops = 15\n";
  F.Compiler = CxxCompiler::Gnu;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

/// A destructor that throws and catches its own exception while an exception
/// unwinds through its frame: the unwind goes on, and
/// std::uncaught_exceptions() counts the exception in flight.
constexpr const char *CarefulFixture = R"cpp(
#include <cstdio>
#include <exception>

struct Careful {
    ~Careful();
};
Careful::~Careful() {
    try {
        throw 5;
    } catch (int v) {
        std::printf("dtor caught %d uncaught=%d\n", v,
                    std::uncaught_exceptions());
    }
}

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) int careful(int x) {
    try {
        Careful c;
        if (x)
            throw x;
        return 0;
    } catch (int v) {
        std::printf("caught %d uncaught=%d\n", v, std::uncaught_exceptions());
        return v;
    }
}
#else
extern "C" int careful(int x);
#endif

int main() {
    std::printf("careful(0) = %d\n", careful(0));
    std::printf("careful(9) = %d\n", careful(9));
}
)cpp";

TEST(ItaniumSourceEH, ADestructorCatchesItsOwnExceptionDuringUnwind) {
  CxxFixture F;
  F.Source = CarefulFixture;
  F.Functions = {"careful"};
  F.Expected = "dtor caught 5 uncaught=0\n"
               "careful(0) = 0\n"
               "dtor caught 5 uncaught=1\n"
               "caught 9 uncaught=0\n"
               "careful(9) = 9\n";
  F.Compiler = CxxCompiler::Clang;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

TEST(ItaniumSourceEH, ADestructorCatchesItsOwnExceptionDuringUnwindWithGCC) {
  CxxFixture F;
  F.Source = CarefulFixture;
  F.Functions = {"careful"};
  F.Expected = "dtor caught 5 uncaught=0\n"
               "careful(0) = 0\n"
               "dtor caught 5 uncaught=1\n"
               "caught 9 uncaught=0\n"
               "careful(9) = 9\n";
  F.Compiler = CxxCompiler::Gnu;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

/// Two threads that unwind through the translated frame at once, each waiting
/// in its cleanup for the other: each catches its own exception.
constexpr const char *ThreadFixture = R"cpp(
#include <atomic>
#include <cstdio>
#include <thread>

std::atomic<int> inside{0};

struct Barrier {
    ~Barrier();
};
// Both threads unwind at once: each waits in its cleanup for the other.
__attribute__((noinline)) Barrier::~Barrier() {
    inside.fetch_add(1);
    while (inside.load() < 2) {
    }
}

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) int worker(int id) {
    try {
        Barrier b;
        throw id;
    } catch (int v) {
        return v * 10;
    }
}
#else
extern "C" int worker(int id);
#endif

int main() {
    int results[2] = {};
    std::thread first([&] { results[0] = worker(1); });
    std::thread second([&] { results[1] = worker(2); });
    first.join();
    second.join();
    std::printf("%d %d\n", results[0], results[1]);
}
)cpp";

TEST(ItaniumSourceEH, TwoThreadsUnwindAtOnceEachWithItsOwnException) {
  CxxFixture F;
  F.Source = ThreadFixture;
  F.Functions = {"worker"};
  F.Expected = "10 20\n";
  F.Compiler = CxxCompiler::Clang;
  F.Flags = {"-pthread"};
  expectTranslatedRunsAsOriginal(F);
}

TEST(ItaniumSourceEH, TwoThreadsUnwindAtOnceEachWithItsOwnExceptionWithGCC) {
  CxxFixture F;
  F.Source = ThreadFixture;
  F.Functions = {"worker"};
  F.Expected = "10 20\n";
  F.Compiler = CxxCompiler::Gnu;
  F.Flags = {"-pthread"};
  expectTranslatedRunsAsOriginal(F);
}

/// A translated handler that rethrows the exception it caught, throws a new
/// one of the same type, or returns, and a frame that only cleans up: the
/// catch matches the program's own type_info, the rethrown object is the one
/// caught, and each object is destroyed once.
constexpr const char *RelayFixture = R"cpp(
#include <cstdio>

struct E {
    int id;
    explicit E(int id) : id(id) {}
    E(const E &o) : id(o.id) { std::puts("copy E"); }
    ~E() { std::printf("~E %d\n", id); }
};
struct Guard {
    const char *name;
    ~Guard() { std::printf("~%s\n", name); }
};

extern "C" __attribute__((noinline)) void raise_int(int value) { throw value; }
// The rest of the program throws an E too, so it keeps E's type_info.
extern "C" __attribute__((noinline)) void raise_e(int id) { throw E(id); }

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) int relay(int mode) {
    const void *seen = nullptr;
    try {
        try {
            Guard g{"inner"};
            throw E(1);
        } catch (E &e) {
            seen = &e;
            Guard g{"handler"};
            if (mode == 0)
                throw;
            if (mode == 1)
                throw E(2);
            return e.id;
        }
    } catch (E &e) {
        std::printf("outer %d same=%d\n", e.id, &e == seen);
        return 10 + e.id;
    }
}

extern "C" __attribute__((noinline)) void pass_through(int value) {
    Guard g{"cleanup only"};
    raise_int(value);
}
#else
extern "C" int relay(int mode);
extern "C" void pass_through(int value);
#endif

int main() {
    for (int mode = 0; mode < 3; ++mode)
        std::printf("relay(%d) = %d\n", mode, relay(mode));
    try {
        pass_through(5);
    } catch (int v) {
        std::printf("main caught %d\n", v);
    }
}
)cpp";

constexpr const char *RelayExpected = "~inner\n"
                                      "~handler\n"
                                      "outer 1 same=1\n"
                                      "~E 1\n"
                                      "relay(0) = 11\n"
                                      "~inner\n"
                                      "~handler\n"
                                      "~E 1\n"
                                      "outer 2 same=0\n"
                                      "~E 2\n"
                                      "relay(1) = 12\n"
                                      "~inner\n"
                                      "~handler\n"
                                      "~E 1\n"
                                      "relay(2) = 1\n"
                                      "~cleanup only\n"
                                      "main caught 5\n";

TEST(ItaniumSourceEH, AHandlerRethrowsTheObjectItCaught) {
  CxxFixture F;
  F.Source = RelayFixture;
  F.Functions = {"relay", "pass_through"};
  F.Expected = RelayExpected;
  F.Compiler = CxxCompiler::Clang;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

TEST(ItaniumSourceEH, AHandlerRethrowsTheObjectItCaughtWithGCC) {
  CxxFixture F;
  F.Source = RelayFixture;
  F.Functions = {"relay", "pass_through"};
  F.Expected = RelayExpected;
  F.Compiler = CxxCompiler::Gnu;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

/// A translated function that recurses and calls an original callback through
/// a pointer, whose throw a translated frame further up catches.
constexpr const char *RecursionFixture = R"cpp(
#include <cstdio>

struct Frame {
    int depth;
    ~Frame();
};
Frame::~Frame() { std::printf("~frame %d\n", depth); }

extern "C" __attribute__((noinline)) int callback(int depth) {
    if (depth == 0)
        throw 100;
    return depth;
}

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) int descend(int depth, int (*cb)(int)) {
    Frame f{depth};
    if (depth == 0)
        return cb(depth);
    if (depth == 2) {
        try {
            return descend(depth - 1, cb);
        } catch (int v) {
            std::printf("caught %d at %d\n", v, depth);
            return v + depth;
        }
    }
    return descend(depth - 1, cb);
}
#else
extern "C" int descend(int depth, int (*cb)(int));
#endif

int main() { std::printf("descend = %d\n", descend(4, callback)); }
)cpp";

TEST(ItaniumSourceEH, RecursionAndACallbackPassTheUnwind) {
  CxxFixture F;
  F.Source = RecursionFixture;
  F.Functions = {"descend"};
  F.Expected = "~frame 0\n"
               "~frame 1\n"
               "caught 100 at 2\n"
               "~frame 2\n"
               "~frame 3\n"
               "~frame 4\n"
               "descend = 102\n";
  F.Compiler = CxxCompiler::Clang;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

TEST(ItaniumSourceEH, RecursionAndACallbackPassTheUnwindWithGCC) {
  CxxFixture F;
  F.Source = RecursionFixture;
  F.Functions = {"descend"};
  F.Expected = "~frame 0\n"
               "~frame 1\n"
               "caught 100 at 2\n"
               "~frame 2\n"
               "~frame 3\n"
               "~frame 4\n"
               "descend = 102\n";
  F.Compiler = CxxCompiler::Gnu;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

/// A translated function whose one call-site range holds three calls that
/// unwind into one landing pad, with a callee-saved register changing between
/// them at -O2: the pad reads what the register held at the call that threw,
/// not what it holds where the range ends.
constexpr const char *ProgressFixture = R"cpp(
#include <cstdio>

extern "C" __attribute__((noinline)) void step(int at, int fail) {
    if (at == fail)
        throw at;
}

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) int progress(int fail) {
    int done = 0;
    try {
        step(1, fail);
        done = 1;
        step(2, fail);
        done = 2;
        step(3, fail);
        done = 3;
    } catch (int at) {
        std::printf("failed at %d after %d\n", at, done);
        return -done;
    }
    return done;
}
#else
extern "C" int progress(int fail);
#endif

int main() {
    for (int fail = 0; fail <= 3; ++fail)
        std::printf("progress(%d) = %d\n", fail, progress(fail));
}
)cpp";

constexpr const char *ProgressExpected = "progress(0) = 3\n"
                                         "failed at 1 after 0\n"
                                         "progress(1) = 0\n"
                                         "failed at 2 after 1\n"
                                         "progress(2) = -1\n"
                                         "failed at 3 after 2\n"
                                         "progress(3) = -2\n";

TEST(ItaniumSourceEH, APadReadsTheRegistersOfTheCallThatThrew) {
  CxxFixture F;
  F.Source = ProgressFixture;
  F.Functions = {"progress"};
  F.Expected = ProgressExpected;
  F.Compiler = CxxCompiler::Clang;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

TEST(ItaniumSourceEH, APadReadsTheRegistersOfTheCallThatThrewWithGCC) {
  CxxFixture F;
  F.Source = ProgressFixture;
  F.Functions = {"progress"};
  F.Expected = ProgressExpected;
  F.Compiler = CxxCompiler::Gnu;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

TEST(ItaniumSourceEH, TheGraphDrawsTheCallsOfOneRowAsOneBlock) {
  // The CFG ends a block at each call that unwinds into a landing pad, so the
  // pad reads the state at that call; the graph, as IDA's, draws the three
  // calls of clang's one row as one block, as it did before that split.
#if !defined(NEVERD_ITANIUM_SOURCE_EH_RUNS) || !defined(__x86_64__) ||         \
    !defined(__linux__)
  GTEST_SKIP() << "builds the fixture with x86-64 Linux clang, which keeps "
                  "the three calls in one call-site row";
#else
  if (!crossTarget().empty())
    GTEST_SKIP() << "reads the host's x86-64 calls";
  const std::string Clang = NEVERD_TEST_CLANG;
  if (Clang.empty() || !llvm::sys::fs::can_execute(Clang))
    GTEST_SKIP() << "no host clang";
  Scratch Dir;
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Source = Dir.file("fixture.cpp");
  ASSERT_TRUE(writeFile(Source, ProgressFixture));
  const std::string Original = programFile(Dir, "original");
  std::string Output;
  ASSERT_EQ(
      run(Clang,
          {"--driver-mode=g++", "-std=c++17", "-O2", Source, "-o", Original},
          Dir, Output),
      0)
      << Output;
  ASSERT_EQ(run(NEVERD_BINARY,
                {"cfg", "--func", "progress", "--json", Original}, Dir, Output),
            0)
      << Output;
  const size_t Brace = Output.find('{');
  ASSERT_NE(Brace, std::string::npos) << Output;
  auto Graph = llvm::json::parse(llvm::StringRef(Output).substr(Brace));
  ASSERT_TRUE(static_cast<bool>(Graph))
      << llvm::toString(Graph.takeError()) << Output;
  const llvm::json::Array *Nodes = Graph->getAsObject()->getArray("nodes");
  ASSERT_NE(Nodes, nullptr) << Output;
  // The block the first call is drawn in, the row's, holds all three; the
  // landing pad's own calls come later.
  uint64_t FirstCall = UINT64_MAX;
  size_t CallsWithFirst = 0;
  for (const llvm::json::Value &Node : *Nodes) {
    uint64_t First = UINT64_MAX;
    size_t Calls = 0;
    if (const auto *Lines = Node.getAsObject()->getArray("disasm"))
      for (const llvm::json::Value &Line : *Lines)
        if (const auto Text = Line.getAsString()) {
          const auto [Address, Instruction] = Text->split(": ");
          uint64_t At = 0;
          if (!Instruction.starts_with("call") ||
              Address.drop_front(2).getAsInteger(16, At))
            continue;
          First = std::min(First, At);
          ++Calls;
        }
    if (First < FirstCall) {
      FirstCall = First;
      CallsWithFirst = Calls;
    }
  }
  EXPECT_EQ(CallsWithFirst, 3u) << Output;
#endif
}

/// A noexcept function that calls a function that throws: the exception ends
/// the program in its frame, through the terminate handler the program set,
/// as the C++ runtime ends it there. Clang states that with a landing pad of
/// its own; GCC leaves every call out of an empty call-site table. The first
/// run throws nothing; the second ends in the handler.
constexpr const char *NoexceptFixture = R"cpp(
#include <cstdio>
#include <cstdlib>
#include <exception>

extern "C" __attribute__((noinline)) void thrower(int v) {
    if (v)
        throw v;
}

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) int careless(int v) noexcept {
    std::printf("careless %d\n", v);
    thrower(v);
    return v + 1;
}
#else
extern "C" int careless(int v) noexcept;
#endif

[[noreturn]] void on_terminate() {
    std::printf("terminate\n");
    std::fflush(stdout);
    std::_Exit(3);
}

int main(int argc, char **) {
    std::set_terminate(on_terminate);
    std::printf("%d\n", careless(0));
    if (argc > 1) {
        try {
            careless(7);
        } catch (int v) {
            std::printf("caught %d\n", v);
        }
    }
}
)cpp";

TEST(ItaniumSourceEH, ANoexceptFunctionEndsTheProgramAsTheOriginalDoes) {
  CxxFixture F;
  F.Source = NoexceptFixture;
  F.Functions = {"careless"};
  F.Expected = "careless 0\n1\n";
  F.Runs = {{}, {"throw"}};
  F.Compiler = CxxCompiler::Clang;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

TEST(ItaniumSourceEH, ANoexceptFunctionEndsTheProgramAsTheOriginalDoesWithGCC) {
  CxxFixture F;
  F.Source = NoexceptFixture;
  F.Functions = {"careless"};
  F.Expected = "careless 0\n1\n";
  F.Runs = {{}, {"throw"}};
  F.Compiler = CxxCompiler::Gnu;
  F.Flags = {};
  expectTranslatedRunsAsOriginal(F);
}

/// GCC at -O2 moves a throw, and the cleanup it runs, into a .cold part with
/// an unwind record of its own. The hot part then makes no call, so its
/// call-site table is empty; its jump to the cold part is no call of the
/// frame that table describes. What the cold part throws passes the hot part
/// on to the caller, and does not end the program.
constexpr const char *ColdPartFixture = R"cpp(
#include <cstdio>

struct Error {
    long v;
};
struct Guard {
    long v;
    ~Guard();
};
Guard::~Guard() { std::printf("~guard %ld\n", v); }

#ifndef NEVERD_TRANSLATED
extern "C" __attribute__((noinline)) long relay(long v) {
    if (v == 7) {
        Guard g{v};
        throw Error{v * 6};
    }
    return v + 1;
}
#else
extern "C" long relay(long v);
#endif

int main(int argc, char **) {
    std::printf("relay %ld\n", relay(argc));
    try {
        relay(argc + 6);
    } catch (const Error &e) {
        std::printf("caught %ld\n", e.v);
    }
}
)cpp";

TEST(ItaniumSourceEH, AColdPartThrowsPastItsHotPartWithGCC) {
  CxxFixture F;
  F.Source = ColdPartFixture;
  F.Functions = {"relay"};
  F.Expected = "relay 2\n~guard 7\ncaught 42\n";
  F.Compiler = CxxCompiler::Gnu;
  // At -O2 the hot part calls nothing through the support routine.
  F.Bridged = false;
  expectTranslatedRunsAsOriginal(F);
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
  GTEST_SKIP() << kUnsupportedItaniumHost;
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
      const std::string Original = programFile(Dir, "original");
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

      // The translated function, with the image storage its C reads where
      // it reads any.
      Translation Translated(Clang, Original, LLVMC, Level, Dir, Support);
      Translated.add({"c_frame"}, /*Bridged=*/true);
      if (testing::Test::HasFatalFailure())
        return;
      ASSERT_EQ(run(Clang,
                    {"-std=c11", Level, "-DNEVERD_TRANSLATED", "-c", CSource,
                     "-o", Dir.file("rest.o")},
                    Dir, Output),
                0)
          << Output;
      const std::string Program = programFile(Dir, "translated");
      std::vector<std::string> Link{
          "--driver-mode=g++", "-std=c++17",      Level, "-I", Support,
          CxxSource,           Dir.file("rest.o")};
      for (const std::string &Object : Translated.objects())
        Link.push_back(Object);
      for (const std::string &File : Translated.supportSources())
        Link.push_back(File);
      Link.insert(Link.end(), {"-o", Program});
      ASSERT_EQ(run(Clang, Link, Dir, Output), 0) << Output;
      std::string Actual;
      EXPECT_EQ(run(Program, {}, Dir, Actual), 0) << Actual;
      EXPECT_EQ(Actual, Expected);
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

/// Builds the Rust \p Fixture with the host rustc at opt-level 2, translates
/// each of \p Functions, with each function of the image's own their C calls
/// that no other object can name (a crate's instance of generic drop glue),
/// to LLVM C and to HighC, and links that C, the original image storage LLVM
/// C reads and the support library with the rest of \p Fixture, built with
/// `--cfg translated` so that it declares them only. For each argument list
/// of \p Runs the program must print what the original prints and end as it
/// ends; the original must print \p Expected in the first run. \p Routes
/// lists the views to translate to: LLVM C (true) and HighC (false).
/// \p Strategy adds rustc options to both builds, as `-C panic=abort`, whose
/// crate functions keep no landing pad. Translated dependencies, including
/// functions from the prebuilt standard library, request their own support.
void expectTranslatedRustRunsAsOriginal(
    const char *Fixture, const std::vector<std::string> &Functions,
    const std::vector<std::vector<std::string>> &Runs,
    const std::string &Expected,
    const std::vector<bool> &Routes = {true, false},
    const std::vector<std::string> &Strategy = {}) {
  const bool Unwinds = !llvm::is_contained(Strategy, "panic=abort");
#ifndef NEVERD_ITANIUM_SOURCE_EH_RUNS
  GTEST_SKIP() << kUnsupportedItaniumHost;
#else
  // A crossTarget builds the crate for the Rust target
  // NEVERD_TEST_EH_RUST_TARGET names (aarch64-unknown-linux-gnu, with a
  // rustc whose sysroot has its std), which the test's Clang links.
  const char *RustTarget = std::getenv("NEVERD_TEST_EH_RUST_TARGET");
  if (!crossTarget().empty() && !RustTarget)
    GTEST_SKIP() << "rustc builds for the host";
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
  const std::string Original = programFile(Dir, "original");
  std::vector<std::string> Cross;
  if (!crossTarget().empty()) {
    Cross = {"--target", RustTarget,
             "-C",       "linker=" + Clang,
             "-C",       "link-arg=--target=" + crossTarget(),
             "-C",       "link-arg=-fuse-ld=lld"};
    for (const std::string &Flag : crossTargetFlags())
      Cross.insert(Cross.end(), {"-C", "link-arg=" + Flag});
  }
  std::vector<std::string> Build{"-C", "opt-level=2", "-g"};
  Build.insert(Build.end(), Cross.begin(), Cross.end());
  Build.insert(Build.end(), Strategy.begin(), Strategy.end());
  Build.insert(Build.end(), {Source, "-o", Original});
  ASSERT_EQ(run(Rustc, Build, Dir, Output), 0) << Output;
  // What the original prints and how it ends, run by run.
  std::vector<std::pair<int, std::string>> Want;
  for (const auto &Args : Runs) {
    std::string Printed;
    const int Status = run(Original, Args, Dir, Printed);
    Want.emplace_back(Status, Printed);
  }
  ASSERT_EQ(Want.front().first, 0) << Want.front().second;
  ASSERT_EQ(Want.front().second, Expected);
  for (const bool LLVMC : Routes) {
    SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
    Translation Translated(Clang, Original, LLVMC, "-O2", Dir, Support);
    Translated.add(Functions, Unwinds);
    if (testing::Test::HasFatalFailure())
      return;
    std::vector<std::string> Link{"-C", "opt-level=2"};
    Link.insert(Link.end(), Cross.begin(), Cross.end());
    Link.insert(Link.end(), Strategy.begin(), Strategy.end());
    Link.insert(Link.end(), {"--cfg", "translated", Source, "-o",
                             programFile(Dir, "translated")});
    for (const std::string &Object : Translated.objects())
      Link.insert(Link.end(), {"-C", "link-arg=" + Object});
    // Each translated dependency can require support independently of the
    // crate's panic strategy.
    for (const std::string &File : Translated.supportSources()) {
      const std::string Object =
          Dir.file(llvm::sys::path::filename(File).str() + ".o");
      ASSERT_EQ(run(Clang,
                    {"--driver-mode=g++", "-O2", "-c", File, "-I", Support,
                     "-o", Object},
                    Dir, Output),
                0)
          << Output;
      Link.insert(Link.end(), {"-C", "link-arg=" + Object});
    }
    if (llvm::any_of(Translated.supportSources(), [](const std::string &File) {
          return llvm::sys::path::extension(File) == ".cpp";
        }))
      Link.insert(Link.end(),
                  {"-C", std::string("link-arg=") + HostCxxLibrary});
    ASSERT_EQ(run(Rustc, Link, Dir, Output), 0) << Output;
    bool Reported = false;
    for (size_t I = 0; I < Runs.size(); ++I) {
      SCOPED_TRACE("run " + std::to_string(I));
      std::string Actual;
      const int Status =
          run(programFile(Dir, "translated"), Runs[I], Dir, Actual);
      EXPECT_EQ(Status, Want[I].first) << Actual;
      EXPECT_EQ(Actual, Want[I].second);
      if ((Status != Want[I].first || Actual != Want[I].second) && !Reported) {
        Reported = true;
        ADD_FAILURE() << mismatchReport(Translated, Rustc, Link,
                                        programFile(Dir, "translated"), Runs[I],
                                        Dir);
      }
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

/// A crate built with `-C panic=abort`: a panic runs the hook and aborts,
/// running no drop, whether the translated function raises it or an original
/// one it calls does.
constexpr const char *RustAbortFixture = R"rust(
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
pub extern "C" fn rust_raise(value: i32) -> i32 {
    if value != 0 {
        panic::panic_any(value);
    }
    value
}

#[cfg(not(translated))]
#[no_mangle]
#[inline(never)]
pub extern "C" fn guarded(fail: i32) -> i32 {
    let _a = Noisy(1);
    rust_raise(fail) + 7
}

#[cfg(not(translated))]
#[no_mangle]
#[inline(never)]
pub extern "C" fn raise_here(fail: i32) -> i32 {
    let _b = Noisy(2);
    if fail != 0 {
        panic::panic_any(fail * 10);
    }
    fail + 1
}

#[cfg(translated)]
extern "C" {
    fn guarded(fail: i32) -> i32;
    fn raise_here(fail: i32) -> i32;
}

fn main() {
    std::hint::black_box(std::ptr::drop_in_place::<Noisy> as unsafe fn(*mut Noisy));
    panic::set_hook(Box::new(|_| println!("hook")));
    println!("guarded = {}", unsafe { guarded(0) });
    println!("raise_here = {}", unsafe { raise_here(0) });
    match std::env::args().nth(1).as_deref() {
        Some("callee") => println!("guarded = {}", unsafe { guarded(3) }),
        Some("here") => println!("raise_here = {}", unsafe { raise_here(3) }),
        _ => {}
    }
    println!("done");
}
)rust";

TEST(ItaniumSourceEH, ARustPanicWithPanicAbortEndsAsTheOriginalDoes) {
  // Under panic=abort the translated functions keep no landing pad: a panic
  // from the original they call, or one they raise, runs the hook and aborts,
  // with no drop, each in a process of its own. LLVM C's raise hands the
  // runtime the payload's vtable in the original image storage, whose code
  // slots its unit names (`neverd.image-code`) for the provider to store.
  expectTranslatedRustRunsAsOriginal(
      RustAbortFixture, {"guarded", "raise_here"}, {{}, {"callee"}, {"here"}},
      "drop 1\nguarded = 7\ndrop 2\nraise_here = 1\ndone\n", {true, false},
      {"-C", "panic=abort"});
}

} // namespace
