//===- HighCParamUsageTests.cpp - Shared parameter-use queries -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve parameter uses while bounding shared expressions and call graphs.

#include "../../../lib/backend/c/HighC/HighCWriter.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/ir/SourceCallTypeHint.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/ReadUnknownArgument.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include <memory>
#include <set>

using namespace neverd;

namespace {
ExprPtr makeParam(int Id) {
  MedVar P;
  P.Kind = MedVar::Param;
  P.Id = Id;
  P.Size = 8;
  P.TheArch = Arch::X64;
  return HighExpr::makeVar(P, NdType::makeInt(8));
}

HighFunc makeFunction(size_t Index) {
  HighFunc F;
  F.Name = "fan_" + std::to_string(Index);
  F.Entry = 0x401000 + Index * 0x100;
  F.ReturnType = NdType::makeInt(8);
  for (int I = 0; I != 6; ++I)
    F.Params.push_back({"arg" + std::to_string(I), NdType::makeInt(8)});
  HighStmt Ret;
  Ret.Kind = StmtKind::Return;
  Ret.RetVal = HighExpr::makeConst(0, 8);
  F.Body.push_back(Ret);
  return F;
}

void addCall(HighFunc &F, const HighFunc &Callee, bool ReadParameters) {
  std::vector<ExprPtr> Arguments;
  for (size_t I = 0; I != F.Params.size(); ++I)
    Arguments.push_back(ReadParameters ? makeParam(static_cast<int>(I))
                                       : HighExpr::makeConst(7, 8));
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall(Callee.Name, Callee.Entry, Arguments);
  F.Body.insert(F.Body.begin(), std::move(Call));
}

TEST(HighCParamUsage, CallTargetsIncludeDeepSharedAndIndirectOperands) {
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  HighCWriter Writer(Out, Options, nullptr);

  auto Arg = HighExpr::makeCall("argument", 0x1010, {});
  auto Lookup = HighExpr::makeCall("lookup", 0x1020, {});
  auto Call = HighExpr::makeCall("indirect", InvalidVA, {Arg});
  Call->IsIndirectCall = true;
  Call->IndirectTarget = Lookup;
  auto Hint = std::make_shared<SourceCallTypeHint>();
  Hint->CallKind = SourceCallTypeHint::Kind::Analyst;
  Call->SourceCallHint = Hint;

  // Reach both the argument and the indirect target through a deep DAG.
  // Keep every level alive so that teardown does not recurse either.
  std::vector<ExprPtr> Chain{Call};
  for (unsigned I = 0; I != 8192; ++I)
    Chain.push_back(HighExpr::makeBinop(NdOp::INT_ADD, Chain.back(), Arg));
  std::set<std::string> Targets;
  Writer.collectCallTargetsExpr(*Chain.back(), Targets);
  EXPECT_EQ(Targets, (std::set<std::string>{"argument", "lookup"}));
  HighFunc F = makeFunction(0);
  F.Body.front().RetVal = Chain.back();
  EXPECT_EQ(Writer.writeIncludes({F}, {}), Targets);
  Writer.writeForwardDecls({F}, Targets);
  EXPECT_NE(Text.find(" argument("), std::string::npos) << Text;
  EXPECT_NE(Text.find(" lookup("), std::string::npos) << Text;
  F.Body.front().RetVal = HighExpr::makeCall("consume", 0x1030, {Chain.back()});
  llvm::SmallVector<const HighExpr *, 4> ExternalCalls;
  Writer.prepareFunctionIdentifiers({F}, ExternalCalls);
  EXPECT_EQ(ExternalCalls.size(), 3u);
  if (ExternalCalls.size() == 3) {
    EXPECT_EQ(ExternalCalls[0], Arg.get());
    EXPECT_EQ(ExternalCalls[1], Lookup.get());
    EXPECT_EQ(ExternalCalls[2], F.Body.front().RetVal.get());
  }
  F.Body.clear();
  while (!Chain.empty())
    Chain.pop_back();
}

TEST(HighCParamUsage, UnitHelpersReachCallsThroughComputedTargets) {
  for (bool Headers : {false, true})
    for (bool Stack : {false, true}) {
      SCOPED_TRACE(testing::Message() << Headers << Stack);
      HighFunc F = makeFunction(0);
      auto Call = HighExpr::makeCall("indirect", InvalidVA, {});
      Call->IsIndirectCall = true;
      Call->Type = F.ReturnType;
      if (Stack) {
        auto Input = HighExpr::makeUndef(8);
        Input->Var = MedVar::makeUnspecified(8, Arch::X64);
        Input->Var.SSAVer = 1;
        Input->Var.AddressOwnerVA = F.Entry;
        Input->Var.StackOff = 32;
        Call->IndirectTarget = Input;
      } else {
        auto Read =
            HighExpr::makeCall("neverd_x87_read_mmx", InvalidVA,
                               {makeParam(0), HighExpr::makeConst(3, 4)});
        Read->IntrinsicId = Intrinsic::X87ContextMMXRead;
        Read->Type = NdType::makeInt(8);
        Call->IndirectTarget = Read;
      }
      F.Body.front().RetVal = Call;
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.Format = BinaryFormat::COFF;
      Options.EmitIncludes = Headers;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      HighCWriter Writer(Out, Options, nullptr);
      Writer.writeAll({F});
      if (Stack) {
        ASSERT_NE(Text.find("#define NEVERD_WIN64_CALL_STACK_U64"),
                  std::string::npos)
            << Text;
        EXPECT_NE(
            Text.find("NEVERD_WIN64_CALL_STACK_U64(", Text.find("fan_0(")),
            std::string::npos)
            << Text;
        if (Headers) {
          const std::string Source = Text + R"c(
static int reads;
static int64_t target(void) { return 42; }
static int64_t wrong(void) { return -1; }
uint64_t neverd_win64_call_stack_u64(uint64_t pc, uint32_t offset) {
  ++reads;
  return (uintptr_t)(pc == 0x401000 && offset == 32 ? target : wrong);
}
int main(void) {
  return fan_0(0, 0, 0, 0, 0, 0) != 42 || reads != 1;
}
)c";
          for (const char *Level : {"-O0", "-O2"})
            source_call_execution_test::compileAndRun(Source, {Level});
        }
      } else {
        const auto Helper = Text.find("neverd_x87_read_mmx_3(");
        ASSERT_NE(Helper, std::string::npos) << Text;
        EXPECT_NE(Text.find("neverd_x87_read_mmx_3(", Helper + 1),
                  std::string::npos)
            << Text;
      }
    }
}

TEST(HighCParamUsage, ComputedCalleesPreserveDistinctExternalSymbols) {
  auto Wrapper = [](size_t Index, const char *Name) {
    HighFunc F = makeFunction(Index);
    auto Lookup = HighExpr::makeCall(Name, 0x501000 + Index * 0x100, {});
    Lookup->Type = NdType::makeInt(8);
    auto Call = HighExpr::makeCall("indirect", InvalidVA, {});
    Call->IsIndirectCall = true;
    Call->IndirectTarget = Lookup;
    Call->Type = F.ReturnType;
    F.Body.front().RetVal = Call;
    return F;
  };
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.EmitIncludes = true;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  HighCWriter Writer(Out, Options, nullptr);
  Writer.writeAll({Wrapper(0, "factory.pick"), Wrapper(1, "factory_pick")});
  auto First = Writer.functionIdentifier("factory.pick");
  auto Second = Writer.functionIdentifier("factory_pick");
  ASSERT_NE(First, Second) << Text;
  EXPECT_NE(Text.find("factory.pick"), std::string::npos) << Text;
  EXPECT_EQ(Second, "factory_pick") << Text;
  EXPECT_NE(Text.find(First + "("), std::string::npos) << Text;
  EXPECT_NE(Text.find(Second + "("), std::string::npos) << Text;
  const std::string Source = Text + R"c(
static int64_t left(void) { return 17; }
static int64_t right(void) { return 42; }
int64_t lookup_left(void) __asm__("factory.pick");
int64_t lookup_left(void) { return (int64_t)(uintptr_t)&left; }
int64_t factory_pick(void) { return (int64_t)(uintptr_t)&right; }
int main(void) {
  return fan_0(0, 0, 0, 0, 0, 0) != 17 || fan_1(0, 0, 0, 0, 0, 0) != 42;
}
)c";
  for (const char *Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Source, {Level});
}

TEST(HighCParamUsage, ASharedCallCanBeReadAfterADiscardedResult) {
  for (bool Read : {false, true}) {
    SCOPED_TRACE(Read);
    auto Lookup = HighExpr::makeCall("fetch_entry", 0x501000, {});
    Lookup->Type = NdType::makeInt(8);
    HighFunc F = makeFunction(0);
    HighStmt Discard;
    Discard.Kind = StmtKind::Call;
    Discard.CallExpr = Lookup;
    F.Body.insert(F.Body.begin(), std::move(Discard));
    if (Read) {
      auto Value = Lookup;
      for (unsigned I = 0; I != 17; ++I)
        Value = HighExpr::makeBinop(NdOp::INT_ADD, Value, Value);
      F.Body.back().RetVal = Value;
    }
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    HighCWriter Writer(Out, Options, nullptr);
    Writer.writeForwardDecls({F}, {"fetch_entry"});
    EXPECT_NE(Text.find(Read ? "extern int64_t fetch_entry("
                             : "extern int fetch_entry("),
              std::string::npos)
        << Text;
  }
}

TEST(HighCParamUsage, IncludeDependenciesReachTheIndirectTarget) {
  HighFunc F = makeFunction(0);
  auto Flag = makeParam(0);
  Flag->Var.Size = 1;
  Flag->Type = NdType::makeInt(1);
  Flag->Type->SourceName = "bool";
  F.Params.front().Type = NdType::makeInt(1);
  auto Callee = HighExpr::makeCall("indirect", InvalidVA, {});
  Callee->IsIndirectCall = true;
  Callee->IndirectTarget = HighExpr::makeBinop(
      NdOp::INT_ADD, makeParam(1),
      HighExpr::makeBinop(NdOp::INT_LEFT, Flag, HighExpr::makeConst(3, 1)));
  F.Body.back().RetVal = Callee;

  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.EmitIncludes = true;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  HighCWriter Writer(Out, Options, nullptr);
  Writer.writeIncludes({F}, {});
  EXPECT_NE(Text.find("#include <stdbool.h>"), std::string::npos) << Text;
}

TEST(HighCParamUsage, DeclaringCallsKeepsAddressOnlyNamesSeparate) {
  for (bool Includes : {false, true}) {
    SCOPED_TRACE(Includes);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.EmitIncludes = Includes;
    HighFunc F = makeFunction(0);
    F.Body.back().RetVal = HighExpr::makeCall("read_clock", 0x401300, {});
    const std::vector<HighFunc> Functions{F};

    std::string Text;
    llvm::raw_string_ostream Out(Text);
    HighCWriter Writer(Out, Options, nullptr);
    Writer.AddressTakenFunctions.insert("reserved_hook");
    auto Calls = Writer.writeIncludes(Functions, {});
    EXPECT_EQ(Calls, (std::set<std::string>{"read_clock"}));
    Writer.writeForwardDecls(Functions, std::move(Calls));
    EXPECT_EQ(Writer.UnitCallTargets, (std::set<std::string>{"read_clock"}));
    EXPECT_TRUE(Writer.FunctionAddressAliases.count("reserved_hook")) << Text;
    EXPECT_NE(Text.find("read_clock("), std::string::npos) << Text;
  }
}

TEST(HighCParamUsage, OnlyTheWin32EntryFrameIsTheSavedCallerWord) {
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF}) {
    CEmitterOptions Options;
    Options.TheArch = Arch::X86;
    Options.Format = Format;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    HighCWriter Writer(Out, Options, nullptr);
    MedVar Word;
    Word.Kind = MedVar::Reg;
    Word.TheArch = Arch::X86;
    Word.Size = 4;
    Word.RegOff = getTargetRegInfo(Arch::X86).FramePointer;
    Word.SSAVer = 0;
    Word.RenameTag = -1;
    auto Entry = HighExpr::makeVar(Word, NdType::makeInt(4));
    EXPECT_EQ(Writer.isCallerFrameEntry(*Entry), Format == BinaryFormat::COFF);
    Entry->Var.SSAVer = 1;
    EXPECT_FALSE(Writer.isCallerFrameEntry(*Entry));
    Entry->Var.SSAVer = 0;
    Entry->Var.Size = 2;
    EXPECT_FALSE(Writer.isCallerFrameEntry(*Entry));
    Entry->Var.Size = 4;
    Entry->Var.RegOff = getTargetRegInfo(Arch::X86).StackPointer;
    EXPECT_FALSE(Writer.isCallerFrameEntry(*Entry));
  }
}

TEST(HighCParamUsage, FilterNeedsBothTheRightRegistersAndAProvenFrameBase) {
  for (Arch Target : {Arch::X64, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(Target));
    const auto &TRI = getTargetRegInfo(Target);
    const auto Registers = TRI.integerParamRegs(BinaryFormat::COFF);
    HighFunc Parent, Filter;
    Parent.Entry = 0x1000;
    Parent.FrameSize = 0x70;
    Filter.Entry = 0x2000;
    Filter.Name = "check";
    Filter.ReturnType = NdType::makeInt(4);
    Filter.Params = {{"pointers", NdType::makePtr(), Registers[0], 0},
                     {"frame", NdType::makePtr(), Registers[1], 1}};
    HighStmt Read;
    Read.Kind = StmtKind::Return;
    Read.RetVal = makeParam(1);
    Filter.Body.push_back(Read);
    HighEHClause Clause;
    Clause.Kind = HighEHClauseKind::SEHExcept;
    Clause.FilterOrActionVA = Filter.Entry;
    CEmitterOptions Options;
    Options.TheArch = Target;
    Options.Format = BinaryFormat::COFF;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    HighCWriter Writer(Out, Options, nullptr);
    Writer.CurrentFunc = &Parent;
    Writer.DefinedFunctionsByAddress.emplace(Filter.Entry, &Filter);
    EXPECT_FALSE(Writer.sehFilterFrameOffset(Clause));
    if (Target == Arch::AArch64) {
      auto &FP = Parent.SEHFuncletRegisters[Filter.Entry][TRI.FramePointer];
      FP.ValueKind = SEHFuncletRegisterValue::Kind::EntryStackOffset;
      FP.Offset = -0x20;
    } else {
      Parent.SEHTerminationFrameBytes[Filter.Entry] = 0x20;
    }
    EXPECT_EQ(Writer.sehFilterFrameOffset(Clause), -0x20);
    Filter.Params[1].Type = NdType::makeInt(4);
    EXPECT_FALSE(Writer.sehFilterFrameOffset(Clause));
    Filter.Params[1].Type = NdType::makeInt(8);
    EXPECT_EQ(Writer.sehFilterFrameOffset(Clause), -0x20);
    Parent.FrameSize = 0x10;
    EXPECT_FALSE(Writer.sehFilterFrameOffset(Clause));
    // A leaf using only caller-provided home slots has a zero-sized
    // allocation. Only an explicit zero displacement proves that entry SP
    // is the establisher. The reference must still have backing storage.
    if (Target == Arch::X64) {
      Parent.FrameSize = 0;
      Parent.FrameHeadroom = 0x18;
      EXPECT_FALSE(Writer.sehFilterFrameOffset(Clause));
      Parent.SEHTerminationFrameBytes.clear();
      EXPECT_FALSE(Writer.sehFilterFrameOffset(Clause));
      Parent.SEHTerminationFrameBytes[Filter.Entry] = 0;
      EXPECT_EQ(Writer.sehFilterFrameOffset(Clause), 0);
      Parent.FrameHeadroom = 0;
      EXPECT_FALSE(Writer.sehFilterFrameOffset(Clause));
    }
    Parent.FrameSize = 0x70;
    Filter.Params.back().RegOff = Registers[0];
    EXPECT_FALSE(Writer.sehFilterFrameOffset(Clause));
  }
}

class RecordParametersDebug : public DebugContext {
public:
  FunctionSym Function;
  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    return Address == Function.Addr ? std::optional(Function) : std::nullopt;
  }
  std::optional<VariableSym> resolveVariable(va_t, int64_t) const override {
    return std::nullopt;
  }
  std::optional<TypeSym> resolveType(uint64_t) const override {
    return std::nullopt;
  }
  std::optional<SourceLoc> sourceLocation(va_t) const override {
    return std::nullopt;
  }
  std::vector<FunctionSym> allFunctions() const override { return {Function}; }
  bool hasInfo() const override { return true; }
};
} // namespace

TEST(HighCParamUsage, MIPSFullGPRReadsKeepTheIncomingWordExtension) {
  std::string Source = "#include <stdint.h>\n";
  std::string Checks;
  unsigned Index = 0;
  for (Arch Architecture :
       {Arch::MIPS64, Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL})
    for (bool Signed : {false, true})
      for (bool DebugType : {false, true})
        for (bool Forwarded : {false, true})
          for (uint16_t ReadBytes : {4, 8}) {
            SCOPED_TRACE(unsigned(Architecture));
            SCOPED_TRACE(Signed);
            SCOPED_TRACE(DebugType);
            SCOPED_TRACE(Forwarded);
            SCOPED_TRACE(ReadBytes);
            const auto Register = getTargetRegInfo(Architecture)
                                      .integerArgumentLayout(BinaryFormat::ELF)
                                      .Registers.front();
            HighFunc Function;
            Function.Entry = 0x1000;
            Function.Name = "entry";
            const auto LogicalType = NdType::makeInt(4, Signed);
            Function.Params.push_back(
                {DebugType ? "arg0" : "value",
                 DebugType ? NdType::makeInt(8) : LogicalType, Register, 0});
            RecordParametersDebug Debug;
            Debug.Function.Addr = Function.Entry;
            Debug.Function.Params = {{"value", LogicalType}};
            CEmitterOptions Options;
            Options.TheArch = Architecture;
            Options.Format = BinaryFormat::ELF;
            std::string Text;
            llvm::raw_string_ostream Out(Text);
            HighCWriter Writer(Out, Options, DebugType ? &Debug : nullptr);
            Writer.CurrentFunc = &Function;
            MedVar Value;
            Value.Kind = Forwarded ? MedVar::Temp : MedVar::Param;
            Value.Id = Forwarded ? 7 : 0;
            Value.Size = ReadBytes;
            Value.TheArch = Architecture;
            if (Forwarded)
              Writer.CopyForward[Writer.varName(Value)] = "value";
            const auto Expression =
                HighExpr::makeVar(Value, NdType::makeInt(ReadBytes, false));
            const std::string Read = Writer.exprStr(*Expression);
            if (ReadBytes == 8) {
              const auto Printed = Writer.printedIntegerType(*Expression);
              ASSERT_TRUE(Printed) << Read;
              EXPECT_EQ(Printed->first, 8);
              EXPECT_TRUE(Printed->second);
            }
            const std::string Name = "probe_" + std::to_string(Index++);
            Source += "uint64_t " + Name + "(" +
                      (Signed ? "int32_t" : "uint32_t") + " value) { return " +
                      Read + "; }\n";
            const std::string Expected = ReadBytes == 8 || Signed
                                             ? "(uint64_t)(int64_t)(int32_t)x"
                                             : "(uint64_t)x";
            Checks += "if (" + Name + "(x) != " + Expected + ") return 1;\n";
          }
  Source += "int main(void) { const uint32_t values[] = "
            "{0, 1, 0x7fffffffU, 0x80000000U, 0x90010001U, 0xffffffffU}; "
            "for (unsigned i = 0; i < sizeof(values)/sizeof(values[0]); ++i) "
            "{ uint32_t x = values[i];\n" +
            Checks + "} return 0; }\n";
  // Execute the emitted integer expressions on the host. The independent
  // MIPS round-trip also checks actual n32/n64 callers and relocated pointers.
  for (const char *Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Source, {Level});
}

TEST(HighCParamUsage, MIPSWordExtensionDoesNotInventRegisterOrPointerBits) {
  for (Arch Architecture : {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64,
                            Arch::MIPS64EL, Arch::AArch64})
    for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::COFF})
      for (bool Register : {false, true})
        for (unsigned Kind = 0; Kind != 3; ++Kind) {
          const bool Pointer = Kind == 1;
          const auto Type = Kind == 2 ? TypeRef()
                            : Pointer ? NdType::makePtr()
                                      : NdType::makeInt(4, false);
          HighFunc Function;
          Function.Entry = 0x1000;
          Function.Params.push_back(
              {"value", Type,
               Register ? getTargetRegInfo(Architecture)
                              .integerArgumentLayout(BinaryFormat::ELF)
                              .Registers.front()
                        : kNoParamReg,
               0});
          CEmitterOptions Options;
          Options.TheArch = Architecture;
          Options.Format = Format;
          std::string Text;
          llvm::raw_string_ostream Out(Text);
          HighCWriter Writer(Out, Options, nullptr);
          Writer.CurrentFunc = &Function;
          MedVar Value;
          Value.Kind = MedVar::Param;
          Value.Id = 0;
          Value.Size = 8;
          const auto Expression = HighExpr::makeVar(Value, NdType::makeInt(8));
          const std::string Read = Writer.exprStr(*Expression);
          const bool Extended =
              Type && Register && Format == BinaryFormat::ELF &&
              isMIPS64(Architecture) && (!Pointer || isMIPSN32(Architecture));
          EXPECT_EQ(Read.find("(int64_t)") != std::string::npos, Extended)
              << unsigned(Architecture) << " " << unsigned(Format) << " "
              << Register << " " << Kind << " " << Read;
        }
}

TEST(HighCParamUsage, UnreadFloatingSuffixKeepsItsDeclaredInterface) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (bool HasReadParameter : {false, true}) {
        SCOPED_TRACE(unsigned(Architecture));
        SCOPED_TRACE(unsigned(Format));
        SCOPED_TRACE(HasReadParameter);
        HighFunc Function;
        Function.Name = "tick";
        Function.Entry = 0x401000;
        Function.ReturnType = NdType::makeVoid();
        RecordParametersDebug Debug;
        Debug.Function.Addr = Function.Entry;
        Debug.Function.Name = Function.Name;
        Debug.Function.ReturnType = Function.ReturnType;
        if (HasReadParameter) {
          Function.Params.push_back({"context", NdType::makePtr(),
                                     getTargetRegInfo(Architecture)
                                         .integerArgumentLayout(Format)
                                         .Registers.front(),
                                     0});
          Debug.Function.Params.push_back({"context", NdType::makePtr()});
        }
        Debug.Function.Params.push_back({"elapsed", NdType::makeFloat(4)});
        Debug.Function.Params.push_back({"scale", NdType::makeFloat(8)});
        Debug.Function.Params.push_back({"flags", NdType::makeInt(4, false)});
        CEmitterOptions Options;
        Options.TheArch = Architecture;
        Options.Format = Format;
        std::string Text;
        llvm::raw_string_ostream Out(Text);
        HighCWriter Writer(Out, Options, &Debug);
        const size_t First = HasReadParameter ? 1 : 0;
        EXPECT_EQ(Writer.unreadDeclaredParams(Function),
                  std::vector<size_t>({First, First + 1, First + 2}));
        Writer.writeAll({Function});
        EXPECT_NE(Text.find("float elapsed, double scale, uint32_t flags"),
                  std::string::npos)
            << Text;
      }
}

TEST(HighCParamUsage, AFloatParametersRegisterIsReadByItsBits) {
  // Code may read the register a float or a double arrives in at any width,
  // as an integer or as a floating value it takes apart.  The text declares
  // the parameter the value it is, which C would convert.
  struct Reading {
    uint16_t Declared, Bytes;
    bool Floating;
  };
  const std::vector<Reading> Readings = {
      {4, 8, false}, {4, 2, false}, {4, 8, true},   {4, 16, false},
      {8, 4, false}, {8, 4, true},  {8, 16, false}, {8, 16, true}};
  const TypeRef Word = NdType::makeInt(8, false);
  HighFunc Function;
  Function.Name = "bits";
  Function.Entry = 0x401000;
  Function.ReturnType = Word;
  RecordParametersDebug Debug;
  Debug.Function.Addr = Function.Entry;
  Debug.Function.Name = Function.Name;
  Debug.Function.ReturnType = Function.ReturnType;
  ExprPtr Sum = HighExpr::makeConst(0, 8);
  std::string Arguments, Expected;
  for (size_t I = 0; I < Readings.size(); ++I) {
    const auto [Declared, Bytes, Floating] = Readings[I];
    const std::string Name = "Value" + std::to_string(I);
    const TypeRef Type = NdType::makeFloat(Declared);
    Function.Params.push_back({Name, Type, x86reg::vectorReg(I), 0});
    Debug.Function.Params.push_back({Name, Type});
    MedVar Register;
    Register.Kind = MedVar::Param;
    Register.Id = static_cast<int>(I);
    Register.Size = Bytes;
    Register.TheArch = Arch::X64;
    const TypeRef Integer = NdType::makeInt(Bytes, false);
    ExprPtr Read =
        Floating ? HighExpr::makeBitCast(
                       HighExpr::makeVar(Register, NdType::makeFloat(Bytes)),
                       Integer)
                 : HighExpr::makeVar(Register, Integer);
    // What the register holds past the declared value is nobody's.
    if (Bytes > 8)
      Read =
          HighExpr::makeBinop(NdOp::SUBBYTES, Read, HighExpr::makeConst(0, 4));
    else if (Bytes < 8)
      Read = HighExpr::makeUnary(NdOp::INT_ZEXT, Read);
    Read->Type = Word;
    const uint64_t Kept =
        std::min(Declared, Bytes) < 8
            ? (uint64_t{1} << 8 * std::min(Declared, Bytes)) - 1
            : ~uint64_t{0};
    Read =
        HighExpr::makeBinop(NdOp::INT_AND, Read, HighExpr::makeConst(Kept, 8));
    Read->Type = Word;
    Sum = HighExpr::makeBinop(NdOp::INT_ADD, Sum, Read);
    Sum->Type = Word;
    const std::string Argument =
        std::to_string(I + 1) + (Declared == 4 ? ".3f" : ".3");
    Arguments += (I ? ", " : "") + Argument;
    Expected += std::string(I ? " + " : "") + "(__builtin_bit_cast(" +
                (Declared == 4 ? "uint32_t" : "uint64_t") + ", " + Argument +
                ") & " + std::to_string(Kept) + "ull)";
  }
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = std::move(Sum);
  Function.Body.push_back(std::move(Return));
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  HighCWriter(Out, Options, &Debug).writeAll({Function});
  // Only the parameters are floating values: nothing is made one on the way.
  for (const char *Made : {"(float)", "(double)", "long double"})
    EXPECT_EQ(Text.find(Made), std::string::npos) << Text;
  source_call_execution_test::compileAndRun(
      Text + "\nint main(void) {\n  return bits(" + Arguments +
      ") != " + Expected + ";\n}\n");
}

TEST(HighCParamUsage, UnplacedSignatureDoesNotInventUnreadFloatingParameters) {
  HighFunc Function;
  Function.Name = "custom_tick";
  Function.Entry = 0x401000;
  Function.ReturnType = NdType::makeVoid();
  RecordParametersDebug Debug;
  Debug.Function.Addr = Function.Entry;
  Debug.Function.PlatformConvention = false;
  Debug.Function.Params = {{"elapsed", NdType::makeFloat(4)}};
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  HighCWriter Writer(Out, Options, &Debug);
  EXPECT_TRUE(Writer.unreadDeclaredParams(Function).empty());
}

TEST(HighCParamUsage, RecordDeclarationsSurviveScalarFunctionSwitches) {
  HighFunc Scalar = makeFunction(0);
  HighFunc Records = makeFunction(1);
  HighFunc DebugOnly = makeFunction(2);
  const TypeRef Record = NdType::makeNamedRecord("Payload", 8);
  Scalar.Params[0].Name = "payload";
  Records.Params[0] = {"payload", NdType::makePtr(Record)};
  Records.Params[1] = {"item", Record};
  RecordParametersDebug Debug;
  Debug.Function.Addr = DebugOnly.Entry;
  Debug.Function.Params = {{"payload", NdType::makePtr(Record)},
                           {"whole", Record},
                           {"same", NdType::makePtr(Record)},
                           {"same", NdType::makeInt(8)},
                           {"arg0", NdType::makePtr(Record)}};
  Debug.Function.PlatformConvention = false;
  MedVar Value;
  Value.Kind = MedVar::Temp;
  Value.Id = 40;
  Value.Size = 8;
  const auto Base = HighExpr::makeVar(Value, NdType::makeInt(8));
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  HighCWriter Writer(OS, Options, &Debug);
  // The value stands for the parameter wherever it is read.
  Writer.CopyForward[Writer.varName(Value)] = "payload";
  // Each function has the same parameter count; both the current function's
  // declarations and a debug-only declaration retain their own authority.
  for (const HighFunc *Function :
       {&Scalar, &Records, &Scalar, &DebugOnly, &Scalar, &Records}) {
    Writer.CurrentFunc = Function;
    EXPECT_EQ(Writer.declaredRecordPointee(*Base),
              Function == &Scalar ? nullptr : Record)
        << Function->Name;
  }
  // With no placement there is no register-to-parameter correspondence.
  // A forwarded record value, an ambiguous name and the machine parameter's
  // own name must all stay untyped as pointers.
  Writer.CurrentFunc = &DebugOnly;
  for (const char *Name : {"whole", "same", "arg0"}) {
    Writer.CopyForward[Writer.varName(Value)] = Name;
    EXPECT_EQ(Writer.declaredRecordPointee(*Base), nullptr) << Name;
  }
  EXPECT_EQ(Writer.declaredRecordPointee(*makeParam(0)), nullptr);
  Writer.CopyForward[Writer.varName(Value)] = "payload";
  Writer.DeclaredCTypes["payload"] = NdType::makeInt(8);
  EXPECT_EQ(Writer.declaredRecordPointee(*Base), nullptr);
  Writer.CurrentFunc = &Records;
  Writer.CopyForward[Writer.varName(Value)] = "item";
  EXPECT_EQ(Writer.declaredRecordPointee(*Base), nullptr);
}

TEST(HighCParamUsage, SharedExpressionVisitsRetainTheActuallyReadParameter) {
  auto F = makeFunction(0);
  ExprPtr Value = makeParam(0);
  for (unsigned I = 0; I != 28; ++I)
    Value = HighExpr::makeBinop(NdOp::INT_ADD, Value, Value);
  F.Body.front().RetVal = Value;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  CEmitterOptions Options;
  HighCWriter Writer(OS, Options, nullptr);
  EXPECT_EQ(Writer.emittedParamIndices(F), std::vector<size_t>({0}));
}

// Go's signature lists a function's parameters, not the registers they fill:
// a string takes two, and its results are none.  The list leaves the
// parameters as a function of no signature prints them, the ones its code
// reads, where it once printed every register up to the last read.
TEST(HighCParamUsage, AGoSignatureCountsNoParameterPositions) {
  auto F = makeFunction(0);
  F.Body.front().RetVal =
      HighExpr::makeBinop(NdOp::INT_ADD, makeParam(0), makeParam(5));
  RecordParametersDebug Debug;
  Debug.Function.Addr = F.Entry;
  Debug.Function.Name = F.Name;
  Debug.Function.PlatformConvention = false;
  Debug.Function.Params = {{"s", NdType::makeInt(8)}};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  std::string Bare, Declared;
  llvm::raw_string_ostream BareOut(Bare), DeclaredOut(Declared);
  HighCWriter Unsigned(BareOut, Options, nullptr);
  HighCWriter Signed(DeclaredOut, Options, &Debug);
  EXPECT_EQ(Unsigned.emittedParamIndices(F), std::vector<size_t>({0, 5}));
  EXPECT_EQ(Signed.emittedParamIndices(F), std::vector<size_t>({0, 5}));
}

TEST(HighCParamUsage, ARecordsWordsAreNamedAndTypedAfterTheirMembers) {
  // concatLen(a, b string), each string in two registers: Go's register ABI
  // passes a in RAX and RBX and b in RCX and RDI, System V's a in RDI and
  // RSI and b in RDX and RCX.  The function reads the lengths.
  const auto Bytes = NdType::makePtr(NdType::makeInt(1, false));
  for (bool Go : {true, false}) {
    SCOPED_TRACE(Go);
    auto String = NdType::makeStruct({Bytes, NdType::makeInt(8)}, 8);
    ASSERT_TRUE(String);
    String->SourceName = "string";
    String->Passing = Go ? NdRecordPassing::Unknown : NdRecordPassing::ByValue;
    String->ScalarLeaves = {{0, 8, false}, {8, 8, false}};
    String->FieldDisplayNames = {"str", "len"};
    String->FieldDisplayOffsets = {0, 8};
    String->FieldDisplayTypes = {Bytes, NdType::makeInt(8)};
    HighFunc F;
    F.Name = "concatLen";
    F.Entry = 0x401000;
    F.ReturnType = NdType::makeInt(8);
    const uint64_t Words[2][4] = {
        {x86reg::RAX, x86reg::RBX, x86reg::RCX, x86reg::RDI},
        {x86reg::RDI, x86reg::RSI, x86reg::RDX, x86reg::RCX}};
    for (int I = 0; I < 4; ++I)
      F.Params.push_back({"arg" + std::to_string(I), NdType::makeInt(8),
                          Words[Go ? 0 : 1][I], I});
    HighStmt Ret;
    Ret.Kind = StmtKind::Return;
    Ret.RetVal = HighExpr::makeBinop(NdOp::INT_ADD, makeParam(1), makeParam(3));
    F.Body.push_back(Ret);
    RecordParametersDebug Debug;
    Debug.Function.Addr = F.Entry;
    Debug.Function.Name = F.Name;
    Debug.Function.ReturnType = NdType::makeInt(8);
    Debug.Function.PlatformConvention = !Go;
    if (Go)
      Debug.Function.CallConv = DebugCallConv::GoRegisterABI;
    Debug.Function.Params = {{"a", String}, {"b", String}};
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    HighCWriter Writer(Out, Options, &Debug);
    Writer.writeAll({F});
    EXPECT_NE(
        Text.find(
            "uint8_t* a_str, int64_t a_len, uint8_t* b_str, int64_t b_len"),
        std::string::npos)
        << Text;
    const size_t Body = Text.rfind('{');
    ASSERT_NE(Body, std::string::npos);
    EXPECT_NE(Text.find("a_len", Body), std::string::npos) << Text;
    EXPECT_NE(Text.find("b_len", Body), std::string::npos) << Text;
  }
}

TEST(HighCParamUsage, RepeatedCallsReuseCompleteDefaultParameterQueries) {
  std::vector<HighFunc> Functions;
  for (size_t I = 0; I != 28; ++I)
    Functions.push_back(makeFunction(I));
  for (size_t I = 0; I + 1 != Functions.size(); ++I) {
    addCall(Functions[I], Functions[I + 1], false);
    addCall(Functions[I], Functions[I + 1], false);
  }
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  CEmitterOptions Options;
  HighCWriter Writer(OS, Options, nullptr);
  Writer.writeAll(Functions);
  for (const auto &F : Functions) {
    EXPECT_EQ(Writer.emittedParamIndices(F),
              std::vector<size_t>({0, 1, 2, 3, 4, 5}));
    EXPECT_NE(Text.find(F.Name + "("), std::string::npos);
  }
}

TEST(HighCParamUsage, AWordAVariadicCalleeReadsIsNoZero) {
  // The callee reads the arguments a call passes: what this one leaves unset
  // takes zero, but for the word its format converts.
  HighFunc Caller = makeFunction(0), Callee = makeFunction(1);
  Callee.IsVariadic = true;
  Callee.Body.front().RetVal = HighExpr::makeBinop(
      NdOp::INT_ADD, makeParam(1),
      HighExpr::makeBinop(NdOp::INT_ADD, makeParam(2), makeParam(3)));
  const auto Read = HighExpr::makeUndef(8);
  Read->Var = ReadUnknownArgument::make(8, Arch::X64);
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr =
      HighExpr::makeCall(Callee.Name, Callee.Entry,
                         {HighExpr::makeConst(7, 8), HighExpr::makeUndef(8),
                          Read, HighExpr::makeUndef(8)});
  Caller.Body.insert(Caller.Body.begin(), std::move(Call));
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  CEmitterOptions Options;
  HighCWriter Writer(OS, Options, nullptr);
  Writer.writeAll({Caller, Callee});
  const llvm::StringRef Printed = llvm::StringRef(Text)
                                      .split("int64_t fan_0(")
                                      .second.split("fan_1(")
                                      .second.split('\n')
                                      .first;
  EXPECT_EQ(Printed.count("__builtin_trap()"), 1u) << Text;
  EXPECT_TRUE(Printed.starts_with("7, 0, (__builtin_trap()")) << Text;
}

TEST(HighCParamUsage, MaterializedI386VariadicWordsStayOnTheStack) {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Format = BinaryFormat::ELF;
  Image.ELFMetadata.emplace();
  for (const char *Name : {".init.text", "__ex_table", "__ksymtab"})
    Image.Sections.emplace_back().Name = Name;

  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  HighCWriter Writer(OS, Options, nullptr);

  HighFunc F;
  F.Name = "format_words";
  F.Entry = 0x1200;
  F.ReturnType = NdType::makeInt(4);
  F.IsVariadic = true;
  F.Params = {{"tag", NdType::makeInt(4), kNoParamReg, 0},
              {"word", NdType::makeInt(4), kNoParamReg, 1}};
  MedVar Word;
  Word.Kind = MedVar::Param;
  Word.Id = 1;
  Word.Size = 4;
  Word.TheArch = Arch::X86;
  HighStmt Ret;
  Ret.Kind = StmtKind::Return;
  Ret.RetVal = HighExpr::makeVar(Word, F.ReturnType);
  F.Body.push_back(Ret);

  HighFunc Caller;
  Caller.Name = "send_words";
  Caller.Entry = 0x1100;
  Caller.ReturnType = F.ReturnType;
  Ret.RetVal = HighExpr::makeCall(
      F.Name, F.Entry, {HighExpr::makeConst(3, 4), HighExpr::makeConst(5, 4)});
  Caller.Body.push_back(Ret);
  Writer.writeAll({Caller, F});
  // Both the caller's prototype and the definition must override -mregparm=3.
  EXPECT_EQ(llvm::StringRef(Text).count("regparm(0)"), 2u) << Text;
  F.UsesNativeVariadicStack = true;
  EXPECT_TRUE(Writer.conventionPrefix(F, std::nullopt).empty());
  F.UsesNativeVariadicStack = false;
  F.Params[0].RegOff = x86reg::RAX;
  EXPECT_TRUE(Writer.conventionPrefix(F, std::nullopt).empty());
  F.Params[0].RegOff = kNoParamReg;
  F.Params[1].MedIndex = -1;
  EXPECT_TRUE(Writer.conventionPrefix(F, std::nullopt).empty());
  F.Params[1].MedIndex = 1;
  F.IsVariadic = false;
  EXPECT_TRUE(Writer.conventionPrefix(F, std::nullopt).empty());
  F.IsVariadic = true;
  Image.IsRelocatable = true;
  EXPECT_TRUE(Writer.conventionPrefix(F, std::nullopt).empty());
}

TEST(HighCParamUsage, RecursiveCallsKeepEveryReadOperand) {
  std::vector<HighFunc> Functions{makeFunction(0), makeFunction(1)};
  addCall(Functions[0], Functions[1], true);
  addCall(Functions[1], Functions[0], true);
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  CEmitterOptions Options;
  HighCWriter Writer(OS, Options, nullptr);
  Writer.writeAll(Functions);
  for (const auto &F : Functions)
    EXPECT_EQ(Writer.emittedParamIndices(F),
              std::vector<size_t>({0, 1, 2, 3, 4, 5}));
}

TEST(HighCParamUsage, SharedCalleesKeepTheirDeclaredOperandProjection) {
  std::vector<HighFunc> Functions;
  for (size_t I = 0; I != 28; ++I) {
    Functions.push_back(makeFunction(I));
    Functions.back().Body.front().RetVal = makeParam(0);
  }
  for (size_t I = 0; I + 1 != Functions.size(); ++I) {
    addCall(Functions[I], Functions[I + 1], true);
    addCall(Functions[I], Functions[I + 1], true);
  }
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  CEmitterOptions Options;
  HighCWriter Writer(OS, Options, nullptr);
  Writer.writeAll(Functions);
  for (const auto &F : Functions) {
    EXPECT_EQ(Writer.emittedParamIndices(F), std::vector<size_t>({0}));
    for (const auto &S : F.Body)
      if (S.Kind == StmtKind::Call) {
        ASSERT_NE(S.CallExpr, nullptr);
        EXPECT_EQ(Writer.printedCallOperands(*S.CallExpr),
                  std::vector<size_t>({0}));
      }
  }
}
