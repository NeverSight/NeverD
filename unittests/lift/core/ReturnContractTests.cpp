//===- ReturnContractTests.cpp - Functions that return no value ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// settleReturnContracts decides, on MedIR and for both C backends, which
/// functions return no value a caller could rely on.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/pipeline/PipelineReturnModelingDetail.h"
#include "../../../lib/pipeline/PipelineWideIntReturnDetail.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/AArch64/LLVMIndirectResult.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedReturnArguments.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/MedShiftedReturnPaths.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/ir/med/X86/X86RegistrationFrame.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace neverd;

namespace {

constexpr va_t CalleeEntry = 0x1000;
constexpr va_t CallerEntry = 0x2000;

MedVar rax(int Version) {
  MedVar Value;
  Value.Kind = MedVar::Reg;
  Value.TheArch = Arch::X64;
  Value.Id = 0;
  Value.SSAVer = Version;
  Value.Size = 8;
  Value.RegOff = x86reg::RAX;
  return Value;
}

MedVar temporary(int Id) {
  MedVar Value;
  Value.Kind = MedVar::Temp;
  Value.TheArch = Arch::X64;
  Value.Id = Id;
  Value.SSAVer = 1;
  Value.Size = 8;
  return Value;
}

/// \p Value at \p Size bytes.
MedVar sized(MedVar Value, uint16_t Size) {
  Value.Size = Size;
  return Value;
}

/// A value of \p Size bytes in the register at \p Offset, which \p Id names
/// apart from the other values there (a register and its narrower views).
MedVar inRegister(uint64_t Offset, uint16_t Size, int Id, int Version) {
  MedVar Value;
  Value.Kind = MedVar::Reg;
  Value.TheArch = Arch::X64;
  Value.Id = Id;
  Value.SSAVer = Version;
  Value.Size = Size;
  Value.RegOff = Offset;
  return Value;
}

MedOp operation(NdOp Opcode, MedVar Output, std::vector<MedVar> Inputs) {
  MedOp Op;
  Op.Opcode = Opcode;
  Op.Output = Output;
  for (const MedVar &Input : Inputs)
    Op.addInput(Input);
  return Op;
}

/// The entry seed of RAX: the register as the function entered it.
MedOp seed() { return operation(NdOp::COPY, rax(0), {rax(0)}); }

MedOp returning(const MedVar &Value) {
  return operation(NdOp::RETURN, {}, {Value});
}

MedFunc function(va_t Entry, std::vector<MedBlock> Blocks) {
  MedFunc Func;
  Func.Entry = Entry;
  Func.Name = "f" + std::to_string(Entry);
  Func.ReturnType = NdType::makeInt(8);
  Func.Blocks = std::move(Blocks);
  for (size_t I = 0; I < Func.Blocks.size(); ++I)
    Func.Blocks[I].Id = static_cast<int>(I);
  return Func;
}

/// A block that returns \p Value after \p Ops.
MedBlock block(std::vector<MedOp> Ops, std::vector<int> Preds = {},
               std::vector<int> Succs = {}) {
  MedBlock Block;
  Block.Ops = std::move(Ops);
  Block.Preds = std::move(Preds);
  Block.Succs = std::move(Succs);
  return Block;
}

/// One path hands back RAX as the function entered it; the other, what
/// \p Last defines.
MedFunc branching(va_t Entry, MedOp Last) {
  const MedVar Value = Last.Output;
  return function(Entry,
                  {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})},
                         {}, {1, 2}),
                   block({returning(rax(0))}, {0}),
                   block({std::move(Last), returning(Value)}, {0})});
}

TEST(ReturnContract, ExplicitX87PrecisionRequiresAnExactIEEEValue) {
  MedVar IEEE = temporary(1);
  IEEE.Size = 8;
  MedVar Extended = temporary(2);
  Extended.Size = 10;
  MedVar Result = temporary(3);
  Result.Size = 10;
  const MedOp Widen = operation(NdOp::FLOAT_FLOAT2FLOAT, Extended, {IEEE});
  auto Width = [&](std::vector<MedOp> Ops) {
    Ops.push_back(returning(Result));
    auto Func = function(CalleeEntry, {block(std::move(Ops))});
    Func.ExplicitX87ReturnValue = true;
    inferMedTypes(Func, Arch::X86);
    return Func.ReturnType->Size;
  };
  EXPECT_EQ(Width({Widen, operation(NdOp::COPY, Result, {Extended})}), 8u);
  EXPECT_EQ(Width({Widen, operation(NdOp::SUBBYTES, Result,
                                    {Extended, MedVar::makeConst(0, 4)})}),
            8u);
  EXPECT_EQ(Width({Widen, operation(NdOp::SUBBYTES, Result,
                                    {Extended, MedVar::makeConst(1, 4)})}),
            10u);
  EXPECT_EQ(
      Width({Widen, operation(NdOp::FLOAT_ADD, Result, {Extended, Extended})}),
      10u);
  EXPECT_EQ(Width({Widen, operation(NdOp::INT_XOR, Result,
                                    {Extended, MedVar::makeConst(1, 10)})}),
            10u);
  EXPECT_EQ(Width({operation(NdOp::LOAD, Result, {IEEE})}), 10u);
}

MedOp callTo(va_t Target, int Version) {
  return operation(
      NdOp::CALL, rax(Version),
      {MedVar::makeConst(Target, 8, ConstantAddressProvenance::CodeAddress)});
}

/// Debug information that declares what some functions return, by their
/// entries, and the prototypes of some routines, by their names.
class DeclaringDebugContext final : public DebugContext {
public:
  std::map<va_t, TypeRef> Returns;
  std::map<std::string, TypeRef> Prototypes;
  std::optional<FunctionSym> resolveFunction(va_t Addr) const override {
    const auto Return = Returns.find(Addr);
    if (Return == Returns.end())
      return std::nullopt;
    FunctionSym Function;
    Function.Addr = Addr;
    Function.ReturnType = Return->second;
    return Function;
  }
  std::optional<FunctionSym>
  resolvePrototype(llvm::StringRef Name) const override {
    const auto Return = Prototypes.find(Name.str());
    if (Return == Prototypes.end())
      return std::nullopt;
    FunctionSym Function;
    Function.Name = Name.str();
    Function.ReturnType = Return->second;
    return Function;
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
  std::vector<FunctionSym> allFunctions() const override { return {}; }
  bool hasInfo() const override { return true; }
};

std::vector<bool> settle(std::vector<MedFunc> Funcs,
                         BinaryFormat Format = BinaryFormat::ELF,
                         const DebugContext *Dbg = nullptr) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = Format;
  PipelineResult Result;
  Result.MedFuncs = std::move(Funcs);
  settleReturnContracts(Image, Result, Dbg);
  std::vector<bool> NoValue;
  for (const MedFunc &Func : Result.MedFuncs)
    NoValue.push_back(Func.ReturnsNoValue);
  return NoValue;
}

/// As settle, returning the functions too.
PipelineResult settled(std::vector<MedFunc> Funcs,
                       BinaryFormat Format = BinaryFormat::ELF) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = Format;
  PipelineResult Result;
  Result.MedFuncs = std::move(Funcs);
  settleReturnContracts(Image, Result, nullptr);
  return Result;
}

/// A callee one path of which hands back RAX as it entered and the other
/// what an unknown call left: no value unless a caller reads one.
MedFunc releasing() {
  return branching(CalleeEntry,
                   operation(NdOp::INDIR_CALL, rax(1), {temporary(5)}));
}

/// A caller that calls the callee, runs \p Ops on what RAX then holds
/// (rax(1)) and returns zero.
MedFunc callerRunning(std::vector<MedOp> Ops) {
  std::vector<MedOp> All = {callTo(CalleeEntry, 1)};
  for (MedOp &Op : Ops)
    All.push_back(std::move(Op));
  All.push_back(returning(MedVar::makeConst(0, 8)));
  return function(CallerEntry, {block(std::move(All))});
}

/// `setcc %al` after the call: RAX keeps the bytes the call left above the
/// one written.  The merged register is rax(2).
std::vector<MedOp> byteSetOverTheResult() {
  return {operation(NdOp::INT_AND, temporary(2),
                    {rax(1), MedVar::makeConst(~0xFFull, 8)}),
          operation(NdOp::INT_ZEXT, temporary(3), {sized(temporary(1), 1)}),
          operation(NdOp::INT_OR, rax(2), {temporary(2), temporary(3)})};
}

std::vector<MedOp> operator+(std::vector<MedOp> Ops, std::vector<MedOp> More) {
  for (MedOp &Op : More)
    Ops.push_back(std::move(Op));
  return Ops;
}

TEST(ReturnContracts, TheRegisterAsTheFunctionEnteredItIsNoValue) {
  EXPECT_EQ(
      settle({function(CalleeEntry, {block({seed(), returning(rax(0))})})}),
      std::vector<bool>{true});
}

// Win64 clang at -O0 spills a four-byte argument in the upper half of
// a push of RAX. The pop restores all of EAX, the inferred return width.
TEST(ReturnContracts, ALocalAboveTheResultDoesNotDefineIt) {
  const auto Spill = [](unsigned At, unsigned Width = 4) {
    const MedVar SP = inRegister(x86reg::RSP, 8, 10, 0);
    const MedVar Slot = inRegister(x86reg::RSP, 8, 10, 1);
    const MedVar Local = temporary(11);
    MedFunc F = function(
        CalleeEntry,
        {block({
            operation(NdOp::INT_SUB, Slot, {SP, MedVar::makeConst(8, 8)}),
            operation(NdOp::STORE, {}, {Slot, rax(0)}),
            operation(NdOp::INT_ADD, Local, {Slot, MedVar::makeConst(At, 8)}),
            operation(NdOp::STORE, {}, {Local, MedVar::makeConst(42, 4)}),
            operation(NdOp::LOAD, rax(1), {Slot}),
            returning(rax(1)),
        })});
    F.CompleteLiftCoverage = true;
    F.ReturnType = NdType::makeInt(Width);
    return F;
  };
  const auto Ignored = [](MedFunc F) -> bool {
    return settle({std::move(F), callerRunning({})}, BinaryFormat::COFF)
        .front();
  };
  EXPECT_TRUE(Ignored(Spill(4)));
  EXPECT_FALSE(Ignored(Spill(3)));
  EXPECT_FALSE(Ignored(Spill(0)));
  EXPECT_FALSE(Ignored(Spill(4, 8)));

  // A Win64 unwind record can identify the push as a fixed allocation.
  // Without a declared return, the inferred width may include the local.
  const auto Allocated = [&](unsigned At) {
    auto F = Spill(At, 8);
    F.FrameSize = 8;
    auto &Ops = F.Blocks.front().Ops;
    Ops[0].Addr = Ops[1].Addr = F.Entry;
    for (size_t I = 2; I != Ops.size(); ++I)
      Ops[I].Addr = F.Entry + I;
    F.ExceptionMetadata = ExceptionFunction{};
    auto &EH = *F.ExceptionMetadata;
    EH.CodeRange = {F.Entry, F.Entry + 16};
    EH.FunctionEntry = F.Entry;
    EH.Encoding = ExceptionEncoding::X64UnwindV1;
    EH.PrologueSize = EH.UnwindVersion = 1;
    auto &Allocation = EH.UnwindOperations.emplace_back();
    Allocation.Kind = UnwindOperationKind::AllocateSmall;
    Allocation.CodeOffset = Allocation.SlotCount = 1;
    Allocation.StackOffset = 8;
    return F;
  };
  EXPECT_TRUE(Ignored(Allocated(4)));
  EXPECT_FALSE(Ignored(Allocated(3)));
  EXPECT_FALSE(Ignored(Allocated(0)));
  EXPECT_FALSE(settle({Allocated(4)}, BinaryFormat::COFF).front());
  EXPECT_FALSE(settle({Allocated(4), callerRunning({})}).front());
  MedFunc WrongSlot = Allocated(4);
  WrongSlot.ExceptionMetadata->UnwindOperations.front().StackOffset = 16;
  EXPECT_FALSE(Ignored(std::move(WrongSlot)));
  MedFunc Later = Allocated(4);
  ++Later.Blocks.front().Ops[1].Addr;
  EXPECT_FALSE(Ignored(std::move(Later)));
  MedFunc Saved = Allocated(4);
  Saved.ExceptionMetadata->UnwindOperations.front().Kind =
      UnwindOperationKind::PushNonVolatile;
  EXPECT_FALSE(Ignored(std::move(Saved)));
  MedFunc Short = Allocated(4);
  Short.ExceptionMetadata->CodeRange.End = Short.Entry + 1;
  EXPECT_FALSE(Ignored(std::move(Short)));
  MedFunc Mismatch = Allocated(4);
  Mismatch.ExceptionMetadata->UnwindOperations.front().OpInfo = 1;
  EXPECT_FALSE(Ignored(std::move(Mismatch)));
  MedFunc WithHandler = Allocated(4);
  WithHandler.ExceptionMetadata->UnwindFlags = 1;
  EXPECT_FALSE(Ignored(std::move(WithHandler)));
  MedFunc Borrowed = Allocated(4);
  Borrowed.CallInfos.emplace_back().Args.push_back(
      Borrowed.Blocks.front().Ops.front().Output);
  EXPECT_FALSE(Ignored(std::move(Borrowed)));
  EXPECT_FALSE(settle({Spill(4)}, BinaryFormat::COFF).front());

  MedFunc Reader = callerRunning(
      {operation(NdOp::STORE, {}, {MedVar::makeConst(0x8000, 8), rax(1)})});
  EXPECT_FALSE(settle({Spill(4), Reader}, BinaryFormat::COFF).front());
  EXPECT_FALSE(settle({Allocated(4), Reader}, BinaryFormat::COFF).front());
  Reader.Entry = 0x3000;
  EXPECT_FALSE(
      settle({Allocated(4), Reader, callerRunning({})}, BinaryFormat::COFF)
          .front());

  MedFunc Escaped = Spill(4);
  Escaped.CallInfos.emplace_back().Args.push_back(
      Escaped.Blocks.front().Ops.front().Output);
  EXPECT_FALSE(Ignored(std::move(Escaped)));
  MedFunc Incomplete = Spill(4);
  Incomplete.CompleteLiftCoverage = false;
  EXPECT_FALSE(Ignored(std::move(Incomplete)));
  const MedFunc Wrapper = function(
      CallerEntry, {block({callTo(CalleeEntry, 1), returning(rax(1))})});
  Reader.Blocks.front().Ops.front() = callTo(CallerEntry, 1);
  EXPECT_FALSE(settle({Spill(4), Wrapper, Reader}, BinaryFormat::COFF).front());
  EXPECT_FALSE(
      settle({Allocated(4), Wrapper, Reader}, BinaryFormat::COFF).front());
}

TEST(ReturnContracts, ATailCanForwardAnOmittedStackCheck) {
  auto Body = [](uint64_t Field) {
    auto TLS =
        operation(NdOp::LOAD, temporary(3), {MedVar::makeConst(Field, 8)});
    TLS.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    const auto Check =
        operation(NdOp::INT_SUB, rax(2), {temporary(4), temporary(3)});
    auto F = function(CalleeEntry, {block({TLS, Check, returning(rax(2))})});
    F.CompleteLiftCoverage = true;
    return F;
  };
  auto Run = [&](MedFunc Callee, bool Tail, MedStackProjection Projection) {
    auto Jump = callTo(CalleeEntry, 1);
    Jump.IsTailCall = Tail;
    auto Caller = function(CallerEntry, {block({Jump, returning(rax(1))})});
    Caller.CompleteLiftCoverage = true;
    BinaryImage Image;
    Image.Format = BinaryFormat::ELF;
    Image.Arch = Arch::X64;
    PipelineResult Result;
    Result.MedFuncs.push_back(Caller);
    auto Read = std::make_shared<OmittedCalleeBodies>();
    Read->Functions = {CallerEntry};
    Read->IncludesSourceParameterReads = true;
    Read->Bodies.push_back(std::make_shared<const MedFunc>(std::move(Callee)));
    Result.OmittedCallees = Read;
    settleReturnContracts(Image, Result, nullptr, Projection);
    EXPECT_EQ(Result.MedFuncs.size(), 1u);
    EXPECT_FALSE(Read->Bodies.front()->ReturnsNoValue);
    return Result.MedFuncs.front().ReturnsNoValue;
  };
  const auto Source = MedStackProjection::Source;
  EXPECT_TRUE(settle({Body(0x28)}).front());
  EXPECT_TRUE(Run(Body(0x28), true, Source));
  EXPECT_FALSE(Run(Body(0x30), true, Source));
  EXPECT_FALSE(Run(Body(0x28), false, Source));
  EXPECT_FALSE(Run(Body(0x28), true, MedStackProjection::Machine));
  auto Other = Body(0x28);
  Other.Blocks.front().Ops.back() = returning(MedVar::makeConst(1, 8));
  EXPECT_FALSE(Run(Other, true, Source));
  auto Mixed = Body(0x28);
  Mixed.Blocks.push_back(block({returning(MedVar::makeConst(7, 8))}));
  Mixed.Blocks.back().Id = 1;
  EXPECT_FALSE(Run(Mixed, true, Source));
  Mixed.Blocks.back().Ops.back() = operation(NdOp::RETURN, {}, {});
  EXPECT_FALSE(Run(Mixed, true, Source));
  auto Declared = Body(0x28);
  Declared.Name = "strcmp";
  EXPECT_FALSE(Run(Declared, true, Source));
  auto Incomplete = Body(0x28);
  Incomplete.CompleteLiftCoverage = false;
  EXPECT_FALSE(Run(Incomplete, true, Source));
  Incomplete.CompleteLiftCoverage = true;
  Incomplete.SkippedSSA = true;
  EXPECT_FALSE(Run(Incomplete, true, Source));
}

TEST(ReturnContracts, OnlyTheTailTargetIsReadForItsCheck) {
  auto Forward = [](uint8_t Field) {
    BinaryImage Image;
    Image.Format = BinaryFormat::ELF;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Base = Image.Entry = CalleeEntry;
    Segment Code;
    Code.VA = CalleeEntry;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Code.Data = {
        0x64, 0x48, 0x8b, 0x04, 0x25, Field, 0, 0, 0, // mov rax,fs:[field]
        0x48, 0x89, 0x44, 0x24, 0xf8,                 // mov [rsp-8],rax
        0x48, 0x8b, 0x44, 0x24, 0xf8,                 // mov rax,[rsp-8]
        0x64, 0x48, 0x2b, 0x04, 0x25, Field, 0, 0, 0, // sub rax,fs:[field]
        0x75, 1,                                      // jne failure
        0xc3,                                         // ret
        0x0f, 0x0b                                    // failure: ud2
    };
    Code.Size = Code.FileSz = Code.Data.size();
    Image.Symbols.push_back(Symbol::makeFunc(CalleeEntry, Code.Size));
    Image.Segments.push_back(std::move(Code));
    auto Call = callTo(CalleeEntry, 1);
    Call.IsTailCall = true;
    auto Caller = function(CallerEntry, {block({Call, returning(rax(1))})});
    Caller.CompleteLiftCoverage = true;
    PipelineResult Result;
    Result.MedFuncs.push_back(std::move(Caller));
    settleReturnContracts(Image, Result, nullptr, MedStackProjection::Source);
    EXPECT_EQ(Result.MedFuncs.size(), 1u);
    EXPECT_FALSE(Result.OmittedCallees);
    return Result.MedFuncs.front().ReturnsNoValue;
  };
  EXPECT_TRUE(Forward(0x28));
  EXPECT_FALSE(Forward(0x30));
}

/// A function that links an exception registration and returns with the link in
/// EAX: the one its prologue read from fs:[0], or the one its epilogue put back
/// there. \p Field is the thread block's field it reads instead.
MedFunc returningALink(bool PutBack, uint64_t Field = 0) {
  const auto Word = [](int Version) {
    MedVar Value = inRegister(x86reg::RAX, 4, 0, Version);
    Value.TheArch = Arch::X86;
    return Value;
  };
  const auto Address = [&] { return MedVar::makeConst(Field, 4); };
  MedOp Read = operation(NdOp::LOAD, Word(1), {Address()});
  Read.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
  std::vector<MedOp> Ops = {Read};
  if (PutBack) {
    // The epilogue reads the link from the frame.
    MedVar Slot = temporary(3);
    Slot.Size = 4;
    Ops.push_back(operation(NdOp::LOAD, Word(2), {Slot}));
    MedOp Write = operation(NdOp::STORE, {}, {Address(), Word(2)});
    Write.MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    Ops.push_back(Write);
  }
  Ops.push_back(returning(Word(PutBack ? 2 : 1)));
  MedFunc Func = function(CalleeEntry, {block(std::move(Ops))});
  Func.ReturnType = NdType::makeInt(4);
  Func.ExceptionMetadata = ExceptionFunction{};
  Func.ExceptionMetadata->Registration = RegistrationChainInfo{};
  return Func;
}

TEST(ReturnContracts, OnlyACompleteRegistrationLinkIdentifiesTheList) {
  MedFunc F = returningALink(/*PutBack=*/true);
  auto &Ops = F.Blocks.front().Ops;
  MedOp Read = Ops.front(), Write = Ops[2];
  EXPECT_EQ(x86RegistrationLink(Read), &Read.Output);
  EXPECT_EQ(x86RegistrationLink(Write), &Write.Inputs[1]);
  Read.Output.Size = 1;
  EXPECT_EQ(x86RegistrationLink(Read), nullptr);
  Read = Ops.front();
  Read.MemoryOrdering = NdMemoryOrdering::Acquire;
  EXPECT_EQ(x86RegistrationLink(Read), nullptr);
  Write.Inputs[1].Size = 2;
  EXPECT_EQ(x86RegistrationLink(Write), nullptr);
  Write = Ops[2];
  Write.NumInputs = 1;
  EXPECT_EQ(x86RegistrationLink(Write), nullptr);
  Write = Ops[2];
  Write.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  EXPECT_EQ(x86RegistrationLink(Write), nullptr);
}

// A function with a registration may leave its link in EAX. A caller
// observing the same value still needs it as a result.
TEST(ReturnContracts, ACallerCanReadTheLinkOfAnExceptionRegistration) {
  const auto NoValue = [](MedFunc Func, bool Read = false) {
    BinaryImage Image;
    Image.Arch = Arch::X86;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits32;
    PipelineResult Result;
    Result.MedFuncs.push_back(std::move(Func));
    if (Read) {
      MedVar Word = inRegister(x86reg::RAX, 4, 0, 1);
      Word.TheArch = Image.Arch;
      const auto Target = MedVar::makeConst(
          CalleeEntry, 4, ConstantAddressProvenance::CodeAddress);
      Result.MedFuncs.push_back(function(
          CallerEntry, {block({operation(NdOp::CALL, Word, {Target}),
                               operation(NdOp::STORE, {},
                                         {MedVar::makeConst(0x8000, 4), Word}),
                               returning(MedVar::makeConst(0, 4))})}));
    }
    settleReturnContracts(Image, Result, nullptr);
    return Result.MedFuncs.front().ReturnsNoValue;
  };
  for (bool PutBack : {false, true}) {
    EXPECT_TRUE(NoValue(returningALink(PutBack)));
    EXPECT_FALSE(NoValue(returningALink(PutBack), /*Read=*/true));
  }
  // Another field of the thread block is a value like any other.
  EXPECT_FALSE(NoValue(returningALink(/*PutBack=*/false, 0x18)));
  // So is the head of the list in a function that links nothing into it.
  MedFunc Walks = returningALink(/*PutBack=*/false);
  Walks.ExceptionMetadata.reset();
  EXPECT_FALSE(NoValue(std::move(Walks)));
}

TEST(ReturnContracts, AArch64SEHLeafRequiresACompleteUnwrittenResult) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  MedVar Link = temporary(9);
  Link.TheArch = Image.Arch;
  MedVar X0 = inRegister(getTargetRegInfo(Image.Arch).IntReturnReg, 8, 1, 1);
  X0.TheArch = Image.Arch;
  constexpr va_t Handler = CalleeEntry + 8;
  MedFunc Leaf = function(CalleeEntry, {block({}, {}, {2}), block({}, {}, {2}),
                                        block({returning(Link)}, {0, 1})});
  Leaf.CompleteLiftCoverage = true;
  Leaf.Blocks[0].StartAddr = CalleeEntry;
  Leaf.Blocks[1].StartAddr = Handler;
  Leaf.Blocks[1].ExceptionalPreds.emplace_back(0, Handler,
                                               ExceptionalEdgeKind::SEHHandler);
  Leaf.Blocks[0].ExceptionalSuccs.emplace_back(1, Handler,
                                               ExceptionalEdgeKind::SEHHandler);
  auto &EH = Leaf.ExceptionMetadata.emplace();
  EH.CodeRange = {CalleeEntry, CalleeEntry + 16};
  EH.Encoding = ExceptionEncoding::ARM64Unpacked;
  EH.Personality = ExceptionPersonality::CSpecificHandler;
  auto &Scope = EH.SEH.emplace().Scopes.emplace_back();
  Scope.GuardedRange = {CalleeEntry, Handler};
  Scope.Kind = SEHScopeKind::CatchAll;
  Scope.HandlerVA = Handler;
  auto IsVoid = [&](std::vector<MedFunc> Functions) -> bool {
    PipelineResult Result;
    Result.MedFuncs = std::move(Functions);
    settleReturnContracts(Image, Result);
    return Result.MedFuncs.front().ReturnsNoValue;
  };
  EXPECT_TRUE(IsVoid({Leaf}));
  MedFunc Partial = Leaf;
  Partial.CompleteLiftCoverage = false;
  EXPECT_FALSE(IsVoid({Partial}));
  MedFunc WrongEntry = Leaf;
  WrongEntry.Blocks[1].StartAddr += 4;
  EXPECT_FALSE(IsVoid({WrongEntry}));
  MedFunc OtherEdge = Leaf;
  OtherEdge.Blocks[1].ExceptionalPreds.front().Kind =
      ExceptionalEdgeKind::CxxCatch;
  EXPECT_FALSE(IsVoid({OtherEdge}));
  MedFunc Written = Leaf;
  Written.Blocks[1].Ops.push_back(
      operation(NdOp::COPY, X0, {MedVar::makeConst(3, 8)}));
  EXPECT_FALSE(IsVoid({Written}));
  MedFunc Calling = Leaf;
  Calling.Blocks[0].Ops.push_back(
      operation(NdOp::CALL, {}, {MedVar::makeConst(CallerEntry, 8)}));
  EXPECT_FALSE(IsVoid({Calling}));
  MedFunc Caller = function(
      CallerEntry,
      {block({operation(NdOp::CALL, X0, {MedVar::makeConst(CalleeEntry, 8)}),
              operation(NdOp::STORE, {}, {temporary(7), X0}),
              returning(Link)})});
  EXPECT_FALSE(IsVoid({Leaf, Caller}));
}

TEST(ReturnContracts, AArch64SourceNeedsAnUnwrittenPathForAFullRegisterInput) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::COFF;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  auto X0 = [&](int Version) {
    auto V = inRegister(TRI.IntReturnReg, TRI.FullRegWidth, 0, Version);
    V.TheArch = Image.Arch;
    return V;
  };
  const auto Word = sized(X0(-1), 4);
  MedFunc F =
      function(CalleeEntry,
               {block({operation(NdOp::COND_BR, {}, {Word})}, {}, {1, 2}),
                block({operation(NdOp::COPY, X0(1), {MedVar::makeConst(7, 8)})},
                      {0}, {2}),
                block({returning(X0(2))}, {0, 1})});
  F.CompleteLiftCoverage = true;
  F.Params.push_back(Word);
  F.Params.front().Kind = MedVar::Param;
  F.TypedParams.push_back({"arg0", NdType::makeInt(4)});
  F.Blocks.back().Phis.push_back(PhiNode{X0(2), {{0, X0(-1)}, {1, X0(1)}}, {}});
  LowFunc Body;
  Body.Entry = CalleeEntry;
  for (MedBlock &B : F.Blocks) {
    LowBlock &L = Body.Blocks.emplace_back();
    L.Id = B.Id;
    L.StartAddr = B.StartAddr = CalleeEntry + B.Id * 4;
    L.Preds = B.Preds;
    L.Succs = B.Succs;
  }
  auto Width = [&](MedStackProjection Projection = MedStackProjection::Source) {
    PipelineResult Probe;
    Probe.MedFuncs.push_back(F);
    Probe.LowFuncs.push_back(Body);
    settleReturnContracts(Image, Probe, nullptr, Projection);
    const auto &G = Probe.MedFuncs.front();
    EXPECT_EQ(G.Params.front().Size, G.TypedParams.front().Type->Size);
    return G.Params.front().Size;
  };
  EXPECT_EQ(Width(), 8u);
  EXPECT_EQ(Width(MedStackProjection::Machine), 4u);
  F.SourceParametersBound = true;
  EXPECT_EQ(Width(), 4u);
  F.SourceParametersBound = false;
  Body.Blocks.front().ExceptionalSuccs.emplace_back();
  EXPECT_EQ(Width(), 4u);
  Body.Blocks.front().ExceptionalSuccs.clear();
  LowOp &Op = Body.Blocks.front().Ops.emplace_back();
  Op.Opcode = NdOp::CALL;
  EXPECT_EQ(Width(), 4u);
  Op.Opcode = NdOp::COPY;
  Op.Output = NdVar::reg(TRI.IntReturnReg, 4);
  Op.addInput(NdVar::cst(1, 4));
  EXPECT_EQ(Width(), 4u);
  Op.Output = NdVar::reg(TRI.IntReturnReg + TRI.FullRegWidth, 4);
  EXPECT_EQ(Width(), 8u);
  Body.TruncatedPathAddresses.push_back(CalleeEntry);
  EXPECT_EQ(Width(), 4u);
}

TEST(ReturnContracts, AArch64IncomingResultRegisterRequiresACallerRead) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::COFF;
  MedVar X0;
  X0.Kind = MedVar::Reg;
  X0.TheArch = Image.Arch;
  X0.RegOff = getTargetRegInfo(Image.Arch).IntReturnReg;
  X0.Size = 8;
  MedVar Argument = X0;
  Argument.Kind = MedVar::Param;
  MedVar Link = temporary(9);
  Link.TheArch = Image.Arch;
  // AArch64 RET reads its link. The callee only writes through its pointer.
  MedFunc Writer = function(
      CalleeEntry,
      {block({operation(NdOp::COPY, X0, {X0}),
              operation(NdOp::STORE, {}, {X0, MedVar::makeConst(7, 8)}),
              returning(Link)})});
  Writer.Params.push_back(Argument);
  PipelineResult Result;
  Result.MedFuncs = {Writer};
  settleReturnContracts(Image, Result);
  EXPECT_TRUE(Result.MedFuncs.front().ReturnsNoValue);

  MedVar Value = X0;
  Value.SSAVer = 1;
  MedFunc Caller = function(
      CallerEntry,
      {block({operation(NdOp::CALL, Value, {MedVar::makeConst(CalleeEntry, 8)}),
              operation(NdOp::STORE, {}, {Argument, Value}),
              returning(Link)})});
  Result.MedFuncs = {Writer, Caller};
  settleReturnContracts(Image, Result);
  EXPECT_FALSE(Result.MedFuncs.front().ReturnsNoValue);

  // A real write supplies a result even with no observed caller.
  Writer.Blocks.front().Ops.insert(
      Writer.Blocks.front().Ops.end() - 1,
      operation(NdOp::COPY, Value, {MedVar::makeConst(1, 8)}));
  Result.MedFuncs = {Writer};
  settleReturnContracts(Image, Result);
  EXPECT_FALSE(Result.MedFuncs.front().ReturnsNoValue);
}

TEST(ReturnContracts, AArch64KernelResultStorageDoesNotReturnScratchX0) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto &TRI = getTargetRegInfo(Image.Arch);
  MedVar X8 = inRegister(TRI.indirectResultReg(), 8, 8, 0);
  MedVar X0 = inRegister(TRI.IntReturnReg, 8, 0, 1);
  MedVar Field = temporary(11), Link = temporary(12);
  X8.TheArch = X0.TheArch = Field.TheArch = Link.TheArch = Image.Arch;
  MedVar Buffer = X8;
  Buffer.Kind = MedVar::Param;
  const auto Save = operation(NdOp::STORE, {}, {X8, X0});
  const auto Next =
      operation(NdOp::INT_ADD, Field, {X8, MedVar::makeConst(16, 8)});
  const auto Last = operation(NdOp::STORE, {}, {Field, X0});
  MedFunc Writer =
      function(CalleeEntry,
               {block({operation(NdOp::COPY, X8, {X8}),
                       operation(NdOp::COPY, X0, {MedVar::makeConst(7, 8)})},
                      {}, {1, 2}),
                block({Save}, {0}, {3}), block({Next, Last, Save}, {0}, {3}),
                block({returning(Link)}, {1, 2})});
  Writer.CC = CallingConv::ARM_AAPCS;
  Writer.CompleteLiftCoverage = true;
  Writer.Blocks.front().StartAddr = CalleeEntry;
  Writer.Params.push_back(Buffer);
  const auto IsVoid = [&](MedFunc Callee, bool Read = false) {
    PipelineResult R;
    R.MedFuncs.push_back(std::move(Callee));
    if (Read)
      R.MedFuncs.push_back(function(
          CallerEntry,
          {block(
              {operation(NdOp::CALL, X0, {MedVar::makeConst(CalleeEntry, 8)}),
               operation(NdOp::STORE, {}, {Field, X0}), returning(Link)})}));
    settleReturnContracts(Image, R, nullptr, MedStackProjection::Source);
    return R.MedFuncs.front().ReturnsNoValue;
  };
  EXPECT_TRUE(IsVoid(Writer));
  EXPECT_FALSE(IsVoid(Writer, true));
  auto Partial = Writer;
  Partial.Blocks[1].Ops.clear();
  EXPECT_FALSE(IsVoid(Partial));
  auto Other = Writer;
  ++Other.Blocks[1].Ops.front().Inputs[0].SSAVer;
  EXPECT_FALSE(IsVoid(Other));
  auto Status = Writer;
  MedVar W0 = inRegister(TRI.IntReturnReg, 4, 2, 2);
  W0.TheArch = Image.Arch;
  Status.Blocks[1].Ops.push_back(
      operation(NdOp::COPY, W0, {MedVar::makeConst(39, 4)}));
  EXPECT_FALSE(IsVoid(Status));
  // A nested constructor has two destinations: a private temporary and
  // the forwarded result area. Only the actual X8 slot proves the latter.
  auto Nested = Writer;
  Nested.ReturnValueEvidence = MedReturnValueEvidence::ReturnsAggregate;
  Nested.Blocks[2].Ops = {Save};
  const auto Target = CallerEntry + 80;
  auto &Calls = Nested.Blocks[1].Ops;
  Calls = {Next, operation(NdOp::CALL, X0, {MedVar::makeConst(Target, 8)})};
  ++Calls.back().Output.SSAVer;
  auto &Construct = Nested.CallInfos.emplace_back();
  Construct.BlockId = 1;
  Construct.OpIdx = 1;
  Construct.TargetAddr = Target;
  Construct.IndirectResultArgument = true;
  Construct.Args = {Field, X8};
  EXPECT_TRUE(IsVoid(Nested));
  EXPECT_FALSE(IsVoid(Nested, true));
  std::swap(Construct.Args.front(), Construct.Args.back());
  EXPECT_FALSE(IsVoid(Nested));
  Status.ReturnValueEvidence = MedReturnValueEvidence::ReturnsAggregate;
  EXPECT_FALSE(IsVoid(Status));
  // Reading the low word of a call result for the next field is not a
  // second machine write to W0. A new W0 or X0 definition still counts.
  auto View = Writer;
  View.Blocks.front().Ops.back() = operation(NdOp::INDIR_CALL, X0, {Link});
  View.Blocks[1].Ops.push_back(
      operation(NdOp::SUBBYTES, W0, {X0, MedVar::makeConst(0, 8)}));
  MedVar LowField = Field;
  ++LowField.SSAVer;
  View.Blocks[1].Ops.push_back(
      operation(NdOp::INT_ADD, LowField, {X8, MedVar::makeConst(8, 8)}));
  View.Blocks[1].Ops.push_back(operation(NdOp::STORE, {}, {LowField, W0}));
  EXPECT_TRUE(IsVoid(View));
  EXPECT_FALSE(IsVoid(View, true));
  auto Changed = View;
  Changed.Blocks[1].Ops[1].Inputs[0] = X8;
  EXPECT_FALSE(IsVoid(Changed));
  Changed = View;
  Changed.Blocks[1].Ops[1].Inputs[1] = MedVar::makeConst(4, 8);
  EXPECT_FALSE(IsVoid(Changed));
  Changed = View;
  MedVar NewX0 = X0;
  ++NewX0.SSAVer;
  Changed.Blocks[1].Ops.push_back(operation(NdOp::INT_ZEXT, NewX0, {W0}));
  EXPECT_FALSE(IsVoid(Changed));
  // The sole return leaves X0 as it entered. Only the non-returning
  // branch writes it, so the whole-function write flag is insufficient.
  auto Entry = Writer;
  MedVar In = X0;
  In.SSAVer = 0;
  MedVar Arg = In;
  Arg.Kind = MedVar::Param;
  Entry.Params.insert(Entry.Params.begin(), Arg);
  Entry.Blocks.front().Ops.back() = operation(NdOp::COPY, In, {In});
  Entry.Blocks[1].Ops = {operation(NdOp::STORE, {}, {X8, In}), returning(Link)};
  Entry.Blocks[1].Succs.clear();
  auto Stop =
      operation(NdOp::CALL, {}, {MedVar::makeConst(CallerEntry + 16, 8)});
  Stop.DoesNotReturn = true;
  Entry.Blocks[2].Ops = {Writer.Blocks.front().Ops.back(), Stop};
  Entry.Blocks[2].Succs.clear();
  Entry.Blocks.resize(3);
  EXPECT_TRUE(IsVoid(Entry));
  EXPECT_FALSE(IsVoid(Entry, true));
  Entry.Blocks[1].Ops.erase(Entry.Blocks[1].Ops.begin());
  EXPECT_FALSE(IsVoid(Entry));
  // A call with an implicit clobber leaves no fresh result after the
  // caller's buffer is filled, even when the return joins several paths.
  auto Clobbered = Writer;
  Clobbered.Blocks[0].Ops.back() =
      operation(NdOp::CALL, {}, {MedVar::makeConst(CallerEntry + 32, 8)});
  for (unsigned I : {1u, 2u})
    Clobbered.Blocks[I].Ops = {
        operation(NdOp::STORE, {}, {X8, MedVar::makeConst(I, 8)})};
  EXPECT_TRUE(IsVoid(Clobbered));
  EXPECT_FALSE(IsVoid(Clobbered, true));

  // Both arms must identify the very same field through complete,
  // full-width definitions. The second arm spells the add in reverse.
  auto Joined = Writer;
  MedVar Saved = inRegister(TRI.IntReturnRegs[1], 8, 17, 1);
  MedVar Left = temporary(21), Right = temporary(22);
  Saved.TheArch = Left.TheArch = Right.TheArch = Image.Arch;
  Joined.Blocks[1].Ops = {
      operation(NdOp::COPY, Saved, {X8}),
      operation(NdOp::INT_ADD, Left, {Saved, MedVar::makeConst(8, 4)})};
  Joined.Blocks[2].Ops = {
      operation(NdOp::INT_ADD, Right, {MedVar::makeConst(8, 8), X8})};
  Joined.Blocks[3].Phis.push_back({Field, {{1, Left}, {2, Right}}, {}});
  Joined.Blocks[3].Ops = {Last, returning(Link)};
  // A field store alone cannot decide whether the function also returns
  // X0. The same address at offset zero is the base on every path.
  EXPECT_FALSE(IsVoid(Joined));
  auto Base = Joined;
  Base.Blocks[1].Ops[1].Inputs[1].ConstVal = 0;
  Base.Blocks[2].Ops[0].Inputs[0].ConstVal = 0;
  EXPECT_TRUE(IsVoid(Base));
  // A terminal memory copy explicitly returns its destination. Its
  // address can be a field, but only for a proven nonempty write.
  MedCallInfo Fill;
  Fill.BlockId = 3;
  Fill.OpIdx = 0;
  Fill.TargetAddr = CallerEntry + 48;
  Fill.TargetName = "memcpy";
  Fill.Args = {Field, X0, MedVar::makeConst(8, 8)};
  Joined.CallInfos.push_back(Fill);
  Joined.Blocks[3].Ops[0] =
      operation(NdOp::CALL, NewX0, {MedVar::makeConst(Fill.TargetAddr, 8)});
  EXPECT_TRUE(IsVoid(Joined));
  EXPECT_FALSE(IsVoid(Joined, true));
  auto Bad = Joined;
  Bad.CallInfos[0].Args.back().ConstVal = 0;
  EXPECT_FALSE(IsVoid(Bad));
  Bad = Joined;
  Bad.CallInfos[0].TargetAddr++;
  EXPECT_FALSE(IsVoid(Bad));
  Bad = Joined;
  Bad.Blocks[1].Ops[0].Opcode = NdOp::LOAD;
  EXPECT_FALSE(IsVoid(Bad));
  Bad = Joined;
  Bad.Blocks[1].Ops[0].Inputs[0] = Left; // unrooted cycle
  EXPECT_FALSE(IsVoid(Bad));
  Bad = Joined;
  Bad.Blocks[1].Ops[0].Inputs[0].Size = 4;
  EXPECT_FALSE(IsVoid(Bad));
  Bad = Joined;
  Bad.Blocks[2].Ops[0].Inputs[1] = X0;
  EXPECT_FALSE(IsVoid(Bad));
  Bad = Joined;
  Bad.Blocks[2].Ops[0].Inputs[0].ConstVal = 16;
  EXPECT_FALSE(IsVoid(Bad));
  Bad = Joined;
  Bad.Blocks[2].Ops[0].Inputs[0].Provenance =
      ConstantAddressProvenance::Address;
  EXPECT_FALSE(IsVoid(Bad));
  Bad = Joined;
  Bad.Blocks[2].Ops.push_back(operation(NdOp::COPY, Left, {X0}));
  EXPECT_FALSE(IsVoid(Bad));
  Bad = Joined;
  Bad.Blocks[3].Phis.front().Args.pop_back();
  EXPECT_FALSE(IsVoid(Bad));
  for (uint64_t Offset : {uint64_t{INT64_MAX}, UINT64_MAX}) {
    Bad = Joined;
    Bad.Blocks[1].Ops[1].Inputs[1] = MedVar::makeConst(Offset, 8);
    Bad.Blocks[2].Ops[0].Inputs[0] = MedVar::makeConst(Offset, 8);
    EXPECT_FALSE(IsVoid(Bad));
  }
  auto Observed = Writer;
  Observed.CallersReadIntegerResult = true;
  EXPECT_FALSE(IsVoid(Observed));
  Writer.CompleteLiftCoverage = false;
  EXPECT_FALSE(IsVoid(Writer));
}

TEST(ReturnContracts, AArch64KernelResultStorageInAnOmittedCallee) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto &TRI = getTargetRegInfo(Image.Arch);
  MedVar X8 = inRegister(TRI.indirectResultReg(), 8, 8, 0);
  MedVar X0 = inRegister(TRI.IntReturnReg, 8, 0, 1);
  MedVar Link = temporary(12);
  X8.TheArch = X0.TheArch = Link.TheArch = Image.Arch;
  MedVar Buffer = X8;
  Buffer.Kind = MedVar::Param;
  const auto Store = operation(NdOp::STORE, {}, {X8, X0});
  MedFunc Writer = function(
      CalleeEntry, {block({operation(NdOp::COPY, X8, {X8}),
                           operation(NdOp::COPY, X0, {MedVar::makeConst(7, 8)}),
                           Store, returning(Link)})});
  MedFunc Wrapper = function(
      CallerEntry,
      {block({operation(NdOp::CALL, X0, {MedVar::makeConst(CalleeEntry, 8)}),
              returning(X0)})});
  for (MedFunc *F : {&Writer, &Wrapper}) {
    F->CC = CallingConv::ARM_AAPCS;
    F->CompleteLiftCoverage = true;
    F->Blocks.front().StartAddr = F->Entry;
    F->Params.push_back(Buffer);
  }
  auto &Call = Wrapper.CallInfos.emplace_back();
  Call.BlockId = Call.OpIdx = 0;
  Call.TargetAddr = CalleeEntry;
  Call.Args.push_back(Buffer);
  Call.IndirectResultArgument = true;
  const auto IsVoid = [&](const MedFunc &Callee, bool Read, bool Omit) {
    PipelineResult R;
    R.MedFuncs.push_back(Wrapper);
    if (Omit) {
      auto Bodies = std::make_shared<OmittedCalleeBodies>();
      Bodies->Bodies.push_back(std::make_shared<const MedFunc>(Callee));
      R.OmittedCallees = std::move(Bodies);
    } else {
      R.MedFuncs.push_back(Callee);
    }
    if (Read)
      R.MedFuncs.push_back(function(
          CallerEntry + 16,
          {block(
              {operation(NdOp::CALL, X0, {MedVar::makeConst(CallerEntry, 8)}),
               Store, returning(Link)})}));
    settleReturnContracts(Image, R, nullptr, MedStackProjection::Source);
    return R.MedFuncs.front().ReturnsNoValue;
  };
  auto Status = Writer;
  auto &Ops = Status.Blocks.front().Ops;
  auto W0 = sized(X0, 4);
  ++W0.SSAVer;
  Ops.insert(Ops.end() - 1,
             operation(NdOp::COPY, W0, {MedVar::makeConst(39, 4)}));
  for (const bool Omit : {false, true}) {
    EXPECT_TRUE(IsVoid(Writer, false, Omit)) << Omit;
    EXPECT_FALSE(IsVoid(Writer, true, Omit)) << Omit;
    EXPECT_FALSE(IsVoid(Status, false, Omit)) << Omit;
  }
  Wrapper.CallInfos.front().IndirectResultArgument = false;
  EXPECT_FALSE(IsVoid(Writer, false, true));
}

TEST(ReturnContracts, AArch64KernelResultStorageSurvivesAPartialLookup) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto &TRI = getTargetRegInfo(Image.Arch);
  auto X8 = inRegister(TRI.indirectResultReg(), 8, 8, 0);
  auto Out = inRegister(TRI.IntReturnReg, 8, 0, 1);
  auto Mid = temporary(1), Last = temporary(2), Link = temporary(3);
  X8.TheArch = Out.TheArch = Mid.TheArch = Last.TheArch = Link.TheArch =
      Image.Arch;
  MedVar Buffer = X8;
  Buffer.Kind = MedVar::Param;
  const auto Zero = MedVar::makeConst(0, 8);
  const auto Target = MedVar::makeConst(CallerEntry + 64, 8);
  const auto Lookup = operation(NdOp::CALL, Out, {Target});
  auto Value = Out;
  Value.SSAVer += 2;
  const auto Save = operation(NdOp::STORE, {}, {X8, Value});
  // The empty result is initialized on entry. A failed lookup only
  // records a diagnostic. Another arm populates the result itself.
  MedFunc Writer = function(
      CalleeEntry,
      {block({operation(NdOp::COPY, X8, {X8}),
              operation(NdOp::INT_ADD, Last, {X8, MedVar::makeConst(16, 8)}),
              operation(NdOp::STORE, {}, {Last, Zero}),
              operation(NdOp::INT_ADD, Mid, {X8, MedVar::makeConst(8, 8)}),
              operation(NdOp::STORE, {}, {Mid, Zero}),
              operation(NdOp::STORE, {}, {X8, Zero})},
             {}, {1, 2}),
       block({Lookup,
              operation(NdOp::STORE, {},
                        {MedVar::makeConst(CallerEntry + 80, 8), Out}),
              returning(Out)},
             {0}),
       block({operation(NdOp::COPY, Value, {MedVar::makeConst(21, 8)}), Save,
              returning(Value)},
             {0})});
  Writer.CC = CallingConv::ARM_AAPCS;
  Writer.CompleteLiftCoverage = true;
  Writer.Blocks.front().StartAddr = CalleeEntry;
  Writer.Params.push_back(Buffer);
  const auto IsVoid = [&](MedFunc F) {
    PipelineResult R;
    R.MedFuncs.push_back(std::move(F));
    settleReturnContracts(Image, R, nullptr, MedStackProjection::Source);
    return R.MedFuncs.front().ReturnsNoValue;
  };
  EXPECT_TRUE(IsVoid(Writer));
  auto Partial = Writer;
  Partial.Blocks.front().Ops[4].Inputs[0] = Last;
  EXPECT_FALSE(IsVoid(Partial));
  auto Forwarded = Writer;
  auto &Ops = Forwarded.Blocks[1].Ops;
  Ops.erase(Ops.begin() + 1);
  EXPECT_FALSE(IsVoid(Forwarded));
  auto Read = Writer;
  Read.CallersReadIntegerResult = true;
  EXPECT_FALSE(IsVoid(Read));
  auto Status = Writer;
  auto W0 = sized(Out, 4);
  ++W0.SSAVer;
  auto &Branch = Status.Blocks[1].Ops;
  Branch.insert(Branch.end() - 1,
                operation(NdOp::COPY, W0, {MedVar::makeConst(39, 4)}));
  EXPECT_FALSE(IsVoid(Status));

  // A loop carries the length in X0 over a comparison. Only the same
  // full-width SSA value, saved before the call, is transparent.
  auto Restored = Writer;
  auto Saved = inRegister(a64reg::X19, 8, 19, 1);
  Saved.TheArch = Image.Arch;
  auto Compared = Out, Resume = Out;
  Compared.SSAVer += 3;
  Resume.SSAVer += 4;
  Restored.Blocks[1].Ops.pop_back();
  Restored.Blocks[1].Succs.push_back(3);
  auto Compare =
      block({operation(NdOp::COPY, Saved, {Out}),
             operation(NdOp::CALL, Compared,
                       {MedVar::makeConst(CallerEntry + 96, 8)}),
             operation(NdOp::STORE, {}, {Last, Compared}),
             operation(NdOp::COPY, Resume, {Out}), returning(Resume)},
            {1});
  Compare.Id = 3;
  Restored.Blocks.push_back(std::move(Compare));
  EXPECT_TRUE(IsVoid(Restored));
  auto Rewritten = Restored;
  Rewritten.Blocks.back().Ops[3].Inputs[0] = Compared;
  EXPECT_FALSE(IsVoid(Rewritten));
  Restored.Blocks.back().Ops.front().Output = sized(Saved, 4);
  EXPECT_FALSE(IsVoid(Restored));

  // A void final helper can populate the cleared storage through
  // an ordinary pointer argument. Not a license to swallow a scalar call.
  auto Delegate = Writer;
  Delegate.Blocks.resize(1);
  auto &Entry = Delegate.Blocks.front();
  Entry.Succs.clear();
  auto &Info = Delegate.CallInfos.emplace_back();
  Info.BlockId = 0;
  Entry.Ops.push_back(operation(NdOp::COPY, Out, {Target}));
  Info.OpIdx = static_cast<int>(Entry.Ops.size());
  Info.TargetAddr = Target.ConstVal;
  Info.Args = {Out, X8};
  Entry.Ops.push_back(operation(NdOp::CALL, {}, {Target}));
  Entry.Ops.push_back(returning(Link));
  EXPECT_TRUE(IsVoid(Delegate));
  Info.Args.back() = Last;
  EXPECT_FALSE(IsVoid(Delegate));
  Info.Args.back() = X8;
  auto StatusResult = Out;
  ++StatusResult.SSAVer;
  Entry.Ops[Info.OpIdx].Output = StatusResult;
  EXPECT_FALSE(IsVoid(Delegate));
}

TEST(ReturnContracts, AArch64KernelResultStorageKeepsTheNativeReturnContract) {
  llvm::LLVMContext Context;
  llvm::Module Module("native-entry", Context);
  Module.setTargetTriple(llvm::Triple("aarch64-unknown-linux-gnu"));
  llvm::IRBuilder<> Builder(Context);
  auto *FT = llvm::FunctionType::get(Builder.getInt64Ty(), {Builder.getPtrTy()},
                                     false);
  for (const bool Void : {false, true}) {
    auto *Body = llvm::Function::Create(FT, llvm::GlobalValue::ExternalLinkage,
                                        Void ? "writes" : "status", Module);
    Body->addFnAttr(kAArch64IndirectResultParam, "0");
    if (Void)
      llvm_value_provenance::markReturnsNoValue(*Body);
    Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Body));
    Builder.CreateRet(Builder.getInt64(1));
  }
  ASSERT_TRUE(stateAArch64IndirectResults(Module).empty());
  for (const bool Void : {false, true}) {
    const char *Name = Void ? "writes" : "status";
    const auto *Entry = Module.getFunction(Name);
    const auto *Body = Module.getFunction(
        std::string(kAArch64IndirectResultBodyPrefix) + Name);
    ASSERT_NE(Entry, nullptr);
    ASSERT_NE(Body, nullptr);
    EXPECT_EQ(llvm_value_provenance::returnsNoValue(*Entry), Void);
    EXPECT_EQ(llvm_value_provenance::returnsNoValue(*Body), Void);
    EXPECT_EQ(Entry->getFunctionType(), FT);
  }
  EXPECT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
}

TEST(ReturnContracts, DefinitionsAndCallsUseTheSameRuntimePrototype) {
  for (const char *Name : {"__cxa_end_catch", "_Unwind_Resume", "free"}) {
    MedFunc Runtime = function(
        CalleeEntry,
        {block({operation(NdOp::COPY, rax(1), {MedVar::makeConst(7, 8)}),
                returning(rax(1))})});
    Runtime.Name = Name;
    EXPECT_EQ(settle({Runtime}), std::vector<bool>{true}) << Name;
  }
  MedFunc Scalar = function(CalleeEntry, {block({seed(), returning(rax(0))})});
  Scalar.Name = "malloc";
  EXPECT_EQ(settle({Scalar}), std::vector<bool>{false});
}

TEST(ReturnContracts, OnlyTheImageEntryNamedByTheCortexMResetVectorIsVoid) {
  constexpr va_t Reset = 0x1080, Fault = 0x10c0;
  BinaryImage Image;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::ELF;
  Image.ARMMicrocontrollerProfile = true;
  Image.Entry = Reset;
  Segment Text;
  Text.VA = 0x1000;
  Text.Size = 0x100;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  llvm::support::endian::write32le(Text.Data.data(), 0x20008000);
  llvm::support::endian::write32le(Text.Data.data() + 4, Reset | 1);
  llvm::support::endian::write32le(Text.Data.data() + 12, Fault | 1);
  Image.Segments.push_back(std::move(Text));

  auto NoResult = [&](va_t Entry, const DebugContext *Debug = nullptr,
                      bool Shared = false) {
    auto R0 = inRegister(armreg::R0, 4, 0, 1);
    R0.TheArch = Arch::ARM;
    auto F = function(
        Entry, {block({operation(NdOp::COPY, R0, {MedVar::makeConst(7, 4)}),
                       returning(R0)})});
    F.ReturnType = NdType::makeInt(4);
    PipelineResult Result;
    Result.MedFuncs.push_back(std::move(F));
    if (Shared) {
      auto Target =
          MedVar::makeConst(Entry, 4, ConstantAddressProvenance::CodeAddress);
      auto Caller = function(
          CallerEntry,
          {block({operation(NdOp::CALL, R0, {Target}), returning(R0)})});
      Caller.ReturnType = NdType::makeInt(4);
      Result.MedFuncs.push_back(std::move(Caller));
    }
    settleReturnContracts(Image, Result, Debug);
    return Result.MedFuncs.front().ReturnsNoValue;
  };
  EXPECT_TRUE(NoResult(Reset));
  EXPECT_FALSE(NoResult(Reset, nullptr, /*Shared=*/true));
  EXPECT_FALSE(NoResult(Fault));
  DeclaringDebugContext Debug;
  Debug.Returns[Reset] = NdType::makeInt(4);
  EXPECT_FALSE(NoResult(Reset, &Debug));
  Image.Entry = Fault;
  EXPECT_FALSE(NoResult(Reset));
  EXPECT_FALSE(NoResult(Fault));
  Image.Entry = Reset;
  Image.ARMMicrocontrollerProfile = false;
  EXPECT_FALSE(NoResult(Reset));
  Image.ARMMicrocontrollerProfile = true;
  Image.Segments.front().Data[4] &= ~1u;
  EXPECT_FALSE(NoResult(Reset));
}

TEST(ReturnContracts, ItaniumConstructionNamesRespectTheTargetABI) {
  for (const char *Name :
       {"_ZN1AC1Ev", "_ZN1AC2Ev", "_ZN1AD0Ev", "_ZN1AD1Ev", "_ZN1AD2Ev",
        "_ZN1A2D1Ev", "_ZN1AD1Evjunk", "_Znot_mangled"})
    for (Arch Architecture : {Arch::X64, Arch::AArch64, Arch::ARM})
      for (BinaryFormat Format : {BinaryFormat::ELF, BinaryFormat::MachO}) {
        BinaryImage Image;
        Image.Arch = Architecture;
        Image.Format = Format;
        PipelineResult Result;
        MedFunc Function = function(
            CalleeEntry,
            {block({operation(NdOp::COPY, rax(1), {MedVar::makeConst(7, 8)}),
                    returning(rax(1))})});
        Function.Name = Name;
        Result.MedFuncs.push_back(std::move(Function));
        // The declaration, rather than the chosen leftover register value,
        // settles the ELF constructor/destructor contract.
        settleReturnContracts(Image, Result, nullptr);
        const bool Special = llvm::StringRef(Name).size() == 9;
        EXPECT_EQ(Result.MedFuncs.front().ReturnsNoValue,
                  Special && Format == BinaryFormat::ELF &&
                      Architecture != Arch::ARM)
            << Name << " " << static_cast<unsigned>(Architecture) << " "
            << static_cast<unsigned>(Format);
      }
}

TEST(ReturnContracts, TheResultOfACalleeThatReturnsNoneIsNoValue) {
  // tail_void: `jmp sink`, where sink hands back RAX as it entered.
  const MedFunc Sink =
      function(CalleeEntry, {block({seed(), returning(rax(0))})});
  const MedFunc TailVoid = function(
      CallerEntry, {block({callTo(CalleeEntry, 1), returning(rax(1))})});
  EXPECT_EQ(settle({TailVoid, Sink}), (std::vector<bool>{true, true}));
}

TEST(ReturnContracts, TheResultOfAnUnknownCalleeIsAValue) {
  // PLT0: what the dynamic linker's resolver returns, the function returns.
  EXPECT_EQ(settle({function(CallerEntry,
                             {block({operation(NdOp::INDIR_CALL, rax(1),
                                               {MedVar::makeConst(0x3FC8, 8)}),
                                     returning(rax(1))})})}),
            std::vector<bool>{false});
}

TEST(ReturnContracts, AnUndefinedPathWithoutADeliberateValueIsNoValue) {
  // One path returns RAX as the caller left it, so no caller can rely on a
  // result, whatever the other path's call leaves.
  EXPECT_EQ(settle({branching(CalleeEntry, operation(NdOp::INDIR_CALL, rax(1),
                                                     {temporary(5)}))}),
            std::vector<bool>{true});
}

TEST(ReturnContracts, AJoinArmNoWriteReachesIsTheRegisterAsItEntered) {
  // __security_init_cookie on MSVC ARM: one way returns what
  // QueryPerformanceCounter left, the other never writes the register.  A
  // function that takes no parameter there has no entry seed of it, so SSA
  // names the entry value at the join's arm version -1.
  PhiNode Merge;
  Merge.Output = rax(2);
  Merge.Args = {{0, rax(-1)}, {1, rax(1)}};
  MedBlock Join = block({returning(rax(2))}, {0, 1});
  Join.Phis.push_back(std::move(Merge));
  EXPECT_EQ(
      settle({function(
          CalleeEntry,
          {block({operation(NdOp::COND_BR, {}, {temporary(9)})}, {}, {1, 2}),
           block({operation(NdOp::INDIR_CALL, rax(1), {temporary(5)})}, {0},
                 {2}),
           std::move(Join)})}),
      std::vector<bool>{true});
}

TEST(ReturnContracts, AChoiceBeforeAConditionalAdjustmentSelectsAValue) {
  // `v = c ? 15 : 10; if (d) v += 7; return v;` beside a path that leaves
  // RAX as it entered: the block that begins the join has another way out,
  // and the choice still decides what the way past the adjustment returns.
  const auto Branch = [](int Condition) {
    return operation(NdOp::COND_BR, {},
                     {MedVar::makeConst(0, 8), temporary(Condition)});
  };
  const auto Set = [](const MedVar &Register, uint64_t Value) {
    return operation(NdOp::COPY, Register, {MedVar::makeConst(Value, 8)});
  };
  PhiNode Chosen;
  Chosen.Output = rax(3);
  Chosen.Args = {{2, rax(1)}, {3, rax(2)}};
  MedBlock Adjusting = block({Branch(10)}, {2, 3}, {5, 6});
  Adjusting.Phis.push_back(std::move(Chosen));
  PhiNode Returned;
  Returned.Output = rax(5);
  Returned.Args = {{4, rax(3)}, {5, rax(4)}};
  MedBlock Shared = block({returning(rax(5))}, {4, 5});
  Shared.Phis.push_back(std::move(Returned));
  EXPECT_EQ(
      settle({function(
          CalleeEntry,
          {block({seed(), Branch(8)}, {}, {1, 7}),
           block({Branch(9)}, {0}, {2, 3}), block({Set(rax(1), 15)}, {1}, {4}),
           block({Set(rax(2), 10)}, {1}, {4}), std::move(Adjusting),
           block({operation(NdOp::INT_ADD, rax(4),
                            {rax(3), MedVar::makeConst(7, 8)})},
                 {4}, {6}),
           std::move(Shared), block({returning(rax(0))}, {0})})}),
      std::vector<bool>{false});
}

TEST(ReturnContracts, MaskedStatusUsesTheMatchingPhiEdge) {
  const auto literal = [](uint64_t N) { return MedVar::makeConst(N, 8); };
  const auto argument = [](int Id) {
    constexpr uint64_t Registers[] = {x86reg::RDI, x86reg::RSI, x86reg::RDX,
                                      x86reg::R8};
    auto V = temporary(Id);
    V.Kind = MedVar::Param;
    V.RegOff = Registers[Id - 6];
    return V;
  };
  const auto Scratch = inRegister(x86reg::RBX, 8, 1, 0);
  const auto Selected = inRegister(x86reg::RBX, 8, 1, 1);
  const auto Joined = inRegister(x86reg::RBX, 8, 1, 2);
  const auto Bit = inRegister(x86reg::RCX, 8, 2, 1);
  const auto Status = inRegister(x86reg::RCX, 8, 2, 2);
  const auto Choose = sized(temporary(3), 1), Take = sized(temporary(4), 1);
  const auto Masked = temporary(5);
  auto F = function(
      CalleeEntry,
      {block({operation(NdOp::COND_BR, {},
                        {literal(CalleeEntry + 8), sized(argument(6), 1)})},
             {}, {1, 2}),
       block(
           {operation(NdOp::INT_AND, Bit, {argument(7), literal(1)}),
            operation(NdOp::INT_NOTEQUAL, Choose, {Bit, literal(0)}),
            operation(NdOp::SELECT, Selected, {Choose, argument(8), Scratch})},
           {0}, {3}),
       block({}, {0}, {3}),
       block({operation(NdOp::INT_AND, Masked, {Status, literal(3)}),
              operation(NdOp::INT_NOTEQUAL, Take, {Masked, literal(0)}),
              operation(NdOp::COND_BR, {}, {literal(CalleeEntry + 20), Take})},
             {1, 2}, {4, 5}),
       block({}, {3}, {5}), block({returning(rax(1))}, {3, 4})});
  F.CompleteLiftCoverage = true;
  for (auto &B : F.Blocks)
    B.StartAddr = CalleeEntry + 4 * B.Id;
  // The result and its status list their predecessors in opposite orders.
  F.Blocks[3].Phis = {{Status, {{1, Bit}, {2, literal(4)}}, std::nullopt},
                      {Joined, {{2, Scratch}, {1, Selected}}, std::nullopt}};
  F.Blocks[5].Phis = {{rax(1), {{3, Joined}, {4, argument(9)}}, std::nullopt}};
  const auto Project = [](MedFunc Body, MedStackProjection Mode =
                                            MedStackProjection::Source) {
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::ELF;
    PipelineResult Result;
    Result.MedFuncs.push_back(std::move(Body));
    settleReturnContracts(Image, Result, nullptr, Mode);
    return Result.MedFuncs.front().Blocks[5].Phis.front().Args;
  };
  EXPECT_EQ(Project(F)[0].second, argument(8));
  EXPECT_EQ(Project(F)[1].second, argument(9));
  EXPECT_EQ(Project(F, MedStackProjection::Machine)[0].second, Joined);
  EXPECT_EQ(settle({F}), std::vector<bool>{false});
  auto &Tags = F.Blocks[3].Phis[0].Args;
  std::swap(Tags[0], Tags[1]);
  EXPECT_EQ(settle({F}), std::vector<bool>{false});
  EXPECT_EQ(Project(F)[0].second, argument(8));

  auto WithOr = F;
  auto &Check = WithOr.Blocks[3].Ops;
  Check[0].Opcode = NdOp::INT_OR;
  Check[0].Inputs[1] = Check[1].Inputs[1] = literal(4);
  EXPECT_EQ(Project(WithOr)[0].second, argument(8));
  Check[1].Inputs[1] = literal(0);
  EXPECT_EQ(Project(WithOr)[0].second, Joined);
  Check[0].Inputs[1] = Check[1].Inputs[1] = literal(5);
  EXPECT_EQ(Project(WithOr)[0].second, Joined);

  // A value defined only on the selecting arm does not dominate the test.
  // A different version or an incomplete peer PHI is not an edge witness.
  auto Local = F;
  const auto OnlyHere = inRegister(x86reg::RDX, 8, 10, 1);
  auto &Ops = Local.Blocks[1].Ops;
  Ops.back().Inputs[1] = OnlyHere;
  Ops.insert(Ops.begin(),
             operation(NdOp::INT_ADD, OnlyHere, {argument(8), literal(1)}));
  EXPECT_EQ(Project(Local)[0].second, Joined);
  const auto Other = inRegister(x86reg::RDX, 8, 10, 2);
  Local.Blocks[5].Phis.push_back({inRegister(x86reg::RDX, 8, 10, 3),
                                  {{3, Other}, {4, OnlyHere}},
                                  std::nullopt});
  EXPECT_EQ(Project(Local)[0].second, Joined);
  Local.Blocks[5].Phis.back().Args = {{3, OnlyHere}};
  EXPECT_EQ(Project(Local)[0].second, Joined);

  // Even with no peer at the return, a PHI at the common split is
  // available on both arms. A second entry to the skip arm breaks this.
  auto Diamond = F;
  auto &Blocks = Diamond.Blocks;
  Blocks.push_back(block({}, {0}, {7}));
  Blocks.push_back(block(Blocks[0].Ops, {0, 6}, {1, 2}));
  for (int Id : {6, 7}) {
    Blocks[Id].Id = Id;
    Blocks[Id].StartAddr = CalleeEntry + 4 * Id;
  }
  Blocks[0].Succs = {6, 7};
  Blocks[0].Ops.back().Inputs[0] = literal(Blocks[7].StartAddr);
  Blocks[1].Preds = Blocks[2].Preds = {7};
  Blocks[7].Phis = {
      {OnlyHere, {{0, argument(8)}, {6, literal(1)}}, std::nullopt}};
  Blocks[1].Ops.back().Inputs[1] = OnlyHere;
  EXPECT_EQ(Project(Diamond)[0].second, OnlyHere);
  Blocks[6].Ops = {
      operation(NdOp::COND_BR, {},
                {literal(Blocks[2].StartAddr), sized(argument(7), 1)})};
  Blocks[6].Succs.push_back(2);
  Blocks[2].Preds.push_back(6);
  EXPECT_EQ(Project(Diamond)[0].second, Joined);

  const auto Reject = [&](auto Change) {
    auto Bad = F;
    Change(Bad.Blocks);
    EXPECT_EQ(settle({std::move(Bad)}), std::vector<bool>{true});
  };
  Reject([&](auto &B) { B[3].Phis[0].Args[0].second = literal(1); });
  Reject([&](auto &B) { B[3].Ops[0].Inputs[1] = literal(7); });
  Reject([&](auto &B) { B[3].Ops[0].Inputs[1] = literal(2); });
  Reject([](auto &B) { B[1].Ops[1].Opcode = NdOp::INT_EQUAL; });
  Reject([](auto &B) { B[3].Ops[1].Opcode = NdOp::INT_EQUAL; });
  Reject([](auto &B) { B[1].Ops[1].Inputs[0].SSAVer = 0; });
  Reject([&](auto &B) { B[1].Ops[2].Inputs[1] = Scratch; });
  Reject([](auto &B) { B[3].Phis[0].Args[0].first = 1; });
  Reject([&](auto &B) { B[3].Phis[0].ExceptionalEntry = literal(1); });
  // A separate use of the same pair is not covered by the taken edge.
  Reject([&](auto &B) { B[5].Phis[0].Args[1].second = Joined; });
  F.Blocks[5].Phis[0].Args[1].second = Joined;
  EXPECT_EQ(Project(F)[1].second, Joined);
}

TEST(ReturnContracts, ACallerThatReadsTheResultKeepsAValue) {
  MedFunc Callee = branching(
      CalleeEntry, operation(NdOp::INDIR_CALL, rax(1), {temporary(5)}));
  // The caller adds 1 to what the callee returns.
  MedFunc Caller = function(
      CallerEntry, {block({callTo(CalleeEntry, 1),
                           operation(NdOp::INT_ADD, rax(2),
                                     {rax(1), MedVar::makeConst(1, 8)}),
                           returning(rax(2))})});
  EXPECT_EQ(settle({std::move(Callee), std::move(Caller)}),
            (std::vector<bool>{false, false}));
}

/// A caller that calls the callee on one path only and merges RAX at the
/// join, then returns what \p Join returns.
MedFunc conditionalCaller(MedVar Untaken, MedOp Return) {
  PhiNode Merge;
  Merge.Output = rax(2);
  Merge.Args = {{0, std::move(Untaken)}, {1, rax(1)}};
  MedBlock Join = block({std::move(Return)}, {0, 1});
  Join.Phis.push_back(std::move(Merge));
  return function(CallerEntry,
                  {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})},
                         {}, {1, 2}),
                   block({callTo(CalleeEntry, 1)}, {0}, {2}), std::move(Join)});
}

TEST(ReturnContracts, AResultOnlyADeadMergeReadsIsNoValue) {
  // init_multithreading: RAX merges where nothing reads it, and the caller
  // returns a constant.
  MedFunc Callee = branching(
      CalleeEntry, operation(NdOp::INDIR_CALL, rax(1), {temporary(5)}));
  MedFunc Caller =
      conditionalCaller(rax(0), returning(MedVar::makeConst(0, 8)));
  EXPECT_EQ(settle({std::move(Callee), std::move(Caller)}),
            (std::vector<bool>{true, false}));
}

TEST(ReturnContracts, AResultAMergeHandsBackIsReadByACallerThatReturnsAValue) {
  // The caller returns 5 on the other path, and no path of the callee shows
  // it means no value (one returns what an unknown call left, the other
  // follows a call that does not return): what the caller hands back from
  // it is a value too.
  MedOp Abort = callTo(0x3000, 2);
  Abort.DoesNotReturn = true;
  MedFunc Callee =
      function(CalleeEntry,
               {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})},
                      {}, {1, 2}),
                block({operation(NdOp::INDIR_CALL, rax(1), {temporary(5)}),
                       returning(rax(1))},
                      {0}),
                block({Abort, returning(rax(2))}, {0})});
  MedFunc Caller =
      conditionalCaller(MedVar::makeConst(5, 8), returning(rax(2)));
  EXPECT_EQ(settle({std::move(Callee), std::move(Caller)}),
            (std::vector<bool>{false, false}));
}

TEST(ReturnContracts, ACalleeAndTheCallerThatHandsItsResultBackReturnNone) {
  // sqlite3_free and sqlite3BtreeClearCursor: the callee's result is read
  // only if the wrapper returns a value, and the wrapper returns one only if
  // the callee does.  Neither does.
  const MedFunc Wrapper = function(
      CallerEntry, {block({callTo(CalleeEntry, 1), returning(rax(1))})});
  EXPECT_EQ(settle({releasing(), Wrapper}), (std::vector<bool>{true, true}));
}

TEST(ReturnContracts, AReadReachesDownThroughACallerThatHandsTheResultBack) {
  // seh_probe: main compares what a wrapper returns, and the wrapper returns
  // what its callee does.  The callee's result is read.
  const MedFunc Wrapper = function(
      CallerEntry, {block({callTo(CalleeEntry, 1), returning(rax(1))})});
  const MedFunc Reader = function(
      0x3000, {block({callTo(CallerEntry, 1),
                      operation(NdOp::STORE, {}, {temporary(7), rax(1)}),
                      returning(MedVar::makeConst(0, 8))})});
  EXPECT_EQ(settle({releasing(), Wrapper, Reader}),
            (std::vector<bool>{false, false, false}));

  // A read of the float a function returns is no read of the integer
  // register it hands back.
  MedFunc Measuring = Wrapper;
  Measuring.ReturnType = NdType::makeFloat(8);
  EXPECT_EQ(settle({releasing(), Measuring, Reader}),
            (std::vector<bool>{true, false, false}));
}

TEST(ReturnContracts, ACalleeNoPathShowsMeansNoValueWaitsForItsCaller) {
  // MSVC's AArch64 cookie check returns the X0 it was given unless the
  // cookie is wrong, when it calls a routine that does not return; every
  // function it guards returns through it.  No path of it shows it means
  // no value, so a caller that hands its result back may be returning what
  // it passed: both keep their values.
  MedOp Abort = callTo(0x3000, 2);
  Abort.DoesNotReturn = true;
  const MedFunc Check =
      function(CalleeEntry,
               {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})},
                      {}, {1, 2}),
                block({operation(NdOp::INDIR_CALL, rax(1), {temporary(5)}),
                       returning(rax(1))},
                      {0}),
                block({Abort, returning(rax(2))}, {0})});
  const MedFunc Guarded = function(
      CallerEntry, {block({callTo(CalleeEntry, 1), returning(rax(1))})});
  EXPECT_EQ(settle({Check, Guarded}), (std::vector<bool>{false, false}));

  // Nothing hands its result back: it returns none, as before.
  EXPECT_EQ(settle({Check}), std::vector<bool>{true});

  // Nor does a caller that is itself settled to return none, whichever of
  // the two is looked at first: one of its paths never wrote the register.
  const MedFunc Early =
      function(CallerEntry,
               {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})},
                      {}, {1, 2}),
                block({returning(rax(0))}, {0}),
                block({callTo(CalleeEntry, 1), returning(rax(1))}, {0})});
  EXPECT_EQ(settle({Check, Early}), (std::vector<bool>{true, true}));
  EXPECT_EQ(settle({Early, Check}), (std::vector<bool>{true, true}));
}

TEST(ReturnContracts, AFunctionThatReturnsWhatItsOwnCallReturnsShowsNothing) {
  // One path returns what an unknown call left, the other what the function
  // itself returns: that it may return nothing is no evidence that it does.
  const MedFunc Recursive =
      function(CalleeEntry,
               {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})},
                      {}, {1, 2}),
                block({operation(NdOp::INDIR_CALL, rax(1), {temporary(5)}),
                       returning(rax(1))},
                      {0}),
                block({callTo(CalleeEntry, 2), returning(rax(2))}, {0})});
  EXPECT_EQ(settle({Recursive}), std::vector<bool>{false});
}

TEST(ReturnContracts, AResultOnlyUnreadViewsOfTheRegisterReadIsNotRead) {
  // sqlite3BtreeIndexMoveto: the lift keeps the narrower views of RAX a
  // function reads anywhere (`eax`, `al`) in step with it, so a call's
  // result is copied into each view and merged where paths join.  Nothing
  // reads these merges.
  const MedVar Entered = inRegister(x86reg::RAX, 4, 1, 0),
               Left = inRegister(x86reg::RAX, 4, 1, 1),
               Joined = inRegister(x86reg::RAX, 4, 1, 2);
  PhiNode Merge;
  Merge.Output = Joined;
  Merge.Args = {{0, Entered}, {1, Left}};
  MedBlock Join = block({returning(MedVar::makeConst(0, 8))}, {0, 1});
  Join.Phis.push_back(std::move(Merge));
  const MedFunc Caller =
      function(CallerEntry,
               {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})},
                      {}, {1, 2}),
                block({callTo(CalleeEntry, 1),
                       operation(NdOp::SUBBYTES, Left,
                                 {rax(1), MedVar::makeConst(0, 4)})},
                      {0}, {2}),
                std::move(Join)});
  EXPECT_EQ(settle({releasing(), Caller}), (std::vector<bool>{true, false}));
}

TEST(ReturnContracts, AnUnreadViewOfTheReturnRegisterReadsNothing) {
  // sqlite3GenerateConstraintChecks: the view of a call's result that not
  // even a merge reads.
  const MedFunc Caller =
      callerRunning({operation(NdOp::SUBBYTES, inRegister(x86reg::RAX, 4, 1, 1),
                               {rax(1), MedVar::makeConst(0, 4)})});
  EXPECT_EQ(settle({releasing(), Caller}), (std::vector<bool>{true, false}));
}

TEST(ReturnContracts, APartialWriteKeepsTheCallBytesReadByAnOuterCaller) {
  constexpr va_t Inner = 0x3000;
  enum Source {
    Whole,
    Unrelated,
    UpperOnly,
    Short,
    Unwritten,
    Declared,
    Unknown,
    Partial,
    Conflicting,
    Unobserved,
    NoSSA,
    Opaque,
    Recursive
  };
  for (bool Mask : {false, true})
    for (Source Kind :
         {Whole, Unrelated, UpperOnly, Short, Unwritten, Declared, Unknown,
          Partial, Conflicting, Unobserved, NoSSA, Opaque, Recursive})
      for (uint16_t Read : {1, 2, 4, 8}) {
        SCOPED_TRACE(testing::Message() << Mask << ':' << Kind << ':' << Read);
        const auto N = MedVar::makeConst(13, 1);
        const auto High = sized(temporary(2), 7);
        auto Call = callTo(Kind == Recursive ? CalleeEntry : Inner, 1);
        if (Kind == Unknown)
          Call = operation(NdOp::INDIR_CALL, rax(1), {temporary(7)});
        std::vector<MedOp> Ops{Call};
        if (Mask) {
          Ops.push_back(operation(NdOp::INT_AND, temporary(2),
                                  {rax(1), MedVar::makeConst(~0xffULL, 8)}));
          Ops.push_back(operation(NdOp::INT_OR, rax(2),
                                  {temporary(2), MedVar::makeConst(13, 8)}));
        } else {
          Ops.push_back(operation(NdOp::SUBBYTES, High,
                                  {rax(1), MedVar::makeConst(1, 8)}));
          Ops.push_back(operation(NdOp::CONCAT, rax(2), {High, N}));
        }
        Ops.push_back(returning(rax(2)));
        auto Wrapper = function(CalleeEntry, {block(std::move(Ops))});
        Wrapper.ReturnType = NdType::makeInt(1);
        Wrapper.DefinedReturnBytes = 1;
        Wrapper.SourceParametersBound = Kind == Declared;
        auto Body = function(
            Inner, {block({operation(NdOp::COPY, rax(1),
                                     {MedVar::makeConst(0x123456789ULL, 8)}),
                           returning(rax(1))})});
        if (Kind == Unwritten)
          Body = function(Inner, {block({seed(), returning(rax(0))})});
        if (Kind == Short)
          Body.ReturnType = NdType::makeInt(1);
        if (Kind == Partial)
          Body.Blocks.push_back(block({returning(rax(0))}));
        if (Kind == NoSSA)
          Body.SkippedSSA = true;
        if (Kind == Opaque)
          Body = function(
              Inner,
              {block({operation(NdOp::INDIR_CALL, rax(1), {temporary(7)}),
                      operation(NdOp::INT_ADD, rax(2),
                                {rax(1), MedVar::makeConst(1, 8)}),
                      returning(rax(2))})});
        if (Kind == Unrelated || Kind == Conflicting) {
          // A flag and its temporary can share the same ID and version.
          // A collision on the returned value itself has no unique proof.
          auto &B = Body.Blocks.front().Ops;
          const auto T = sized(temporary(Kind == Unrelated ? 7 : 0), 1);
          auto Flag = T;
          Flag.Kind = MedVar::Flag;
          const auto Zero = MedVar::makeConst(0, 1);
          B.insert(B.begin(), operation(NdOp::INT_EQUAL, T, {Zero, Zero}));
          B.insert(B.begin(), operation(NdOp::INT_EQUAL, Flag, {Zero, Zero}));
        }
        const auto Slice = sized(temporary(3), Kind == UpperOnly ? 1 : Read);
        const auto Offset =
            MedVar::makeConst(Kind == UpperOnly ? Read - 1 : 0, 8);
        auto Caller =
            callerRunning({operation(NdOp::SUBBYTES, Slice, {rax(1), Offset}),
                           operation(NdOp::STORE, {}, {temporary(4), Slice})});
        if (Kind == Unobserved)
          Caller = callerRunning({});
        const auto R =
            Mask ? settled({Caller, Wrapper, Body}, BinaryFormat::COFF)
                 : settled({Body, Wrapper, Caller}, BinaryFormat::COFF);
        const auto &After = R.MedFuncs[1];
        const bool Complete =
            Kind == Whole || Kind == Unrelated || Kind == UpperOnly;
        const unsigned Width = Complete ? Read : 1;
        ASSERT_TRUE(After.ReturnType);
        EXPECT_EQ(After.ReturnType->Size, Width);
        EXPECT_EQ(After.DefinedReturnBytes, Width == 8 ? 0u : Width);
        if (Width > 1)
          EXPECT_FALSE(R.MedFuncs[Mask ? 2 : 0].ReturnsNoValue);
      }
}

TEST(ReturnContracts, TheBytesASetccMergesOverReadNothing) {
  // `call release; setne %al; mov %al, (%rbx)`: the store reads the byte
  // written, not what the call left above it.  The merge then reads zero in
  // place of the result of a call that returns none.
  const MedVar Low = sized(temporary(4), 1);
  const MedFunc Caller = callerRunning(
      byteSetOverTheResult() +
      std::vector<MedOp>{
          operation(NdOp::SUBBYTES, Low, {rax(2), MedVar::makeConst(0, 8)}),
          operation(NdOp::STORE, {}, {temporary(7), Low})});
  const PipelineResult Result = settled({releasing(), Caller});
  EXPECT_TRUE(Result.MedFuncs[0].ReturnsNoValue);
  const MedOp &Kept = Result.MedFuncs[1].Blocks[0].Ops[1];
  ASSERT_EQ(Kept.Opcode, NdOp::INT_AND);
  EXPECT_TRUE(Kept.Inputs[0].isConst() && Kept.Inputs[0].ConstVal == 0);

  // A store of the whole register reads what the call left.
  const MedFunc Whole = callerRunning(
      byteSetOverTheResult() +
      std::vector<MedOp>{operation(NdOp::STORE, {}, {temporary(7), rax(2)})});
  const PipelineResult Read = settled({releasing(), Whole});
  EXPECT_FALSE(Read.MedFuncs[0].ReturnsNoValue);
  EXPECT_FALSE(Read.MedFuncs[1].Blocks[0].Ops[1].Inputs[0].isConst());
}

TEST(ReturnContracts, AnAndWithAZeroExtendedByteReadsOneByte) {
  // sub_59DC0: `call sqlite3_free; sete %al; and %eax, %ebx` where EBX holds
  // a zero-extended flag.  The bytes of EAX above AL, which the call left,
  // meet zero bytes; a 32-bit store of the result reads none of them.
  const MedVar Eax = sized(temporary(4), 4);
  const auto Ebx = [](int Version) {
    return inRegister(x86reg::RBX, 4, 2, Version);
  };
  const std::vector<MedOp> Anded = {
      operation(NdOp::SUBBYTES, Eax, {rax(2), MedVar::makeConst(0, 8)}),
      operation(NdOp::INT_AND, Ebx(2), {Ebx(1), Eax}),
      operation(NdOp::STORE, {}, {temporary(7), Ebx(2)})};
  const MedFunc Flag =
      callerRunning(std::vector<MedOp>{operation(NdOp::INT_ZEXT, Ebx(1),
                                                 {sized(temporary(6), 1)})} +
                    byteSetOverTheResult() + Anded);
  EXPECT_EQ(settle({releasing(), Flag}), (std::vector<bool>{true, false}));

  // An EBX of unknown bytes shows every byte of EAX.
  const MedFunc Unknown = callerRunning(byteSetOverTheResult() + Anded);
  EXPECT_EQ(settle({releasing(), Unknown}), (std::vector<bool>{false, false}));

  // A flag ANDed around a loop stays the byte it started as: the merge at
  // the loop's head is zero above its low byte because every arm is.
  PhiNode Head;
  Head.Output = Ebx(1);
  Head.Args = {{0, Ebx(0)}, {1, Ebx(2)}};
  std::vector<MedOp> Body = {callTo(CalleeEntry, 1)};
  for (MedOp &Op : byteSetOverTheResult() + Anded)
    Body.push_back(std::move(Op));
  Body.push_back(operation(NdOp::COND_BR, {}, {temporary(9)}));
  MedBlock Loop = block(std::move(Body), {0, 1}, {1, 2});
  Loop.Phis.push_back(std::move(Head));
  const MedFunc Looping = function(
      CallerEntry,
      {block({operation(NdOp::INT_ZEXT, Ebx(0), {sized(temporary(6), 1)})}, {},
             {1}),
       std::move(Loop), block({returning(MedVar::makeConst(0, 8))}, {1})});
  EXPECT_EQ(settle({releasing(), Looping}), (std::vector<bool>{true, false}));
}

TEST(ReturnContracts, ALeftShiftReadsNothingAboveTheBytesRead) {
  // sqlite3_progress_handler: `setne %al; shl $6, %eax; mov %al, 0x6e(%rbx)`.
  // A left shift moves bits up only, so the byte stored comes from AL.
  const MedVar Eax = sized(temporary(4), 4), Shifted = sized(temporary(5), 4),
               Low = sized(temporary(6), 1);
  const MedFunc Caller = callerRunning(
      byteSetOverTheResult() +
      std::vector<MedOp>{
          operation(NdOp::SUBBYTES, Eax, {rax(2), MedVar::makeConst(0, 8)}),
          operation(NdOp::INT_LEFT, Shifted, {Eax, MedVar::makeConst(6, 4)}),
          operation(NdOp::SUBBYTES, Low, {Shifted, MedVar::makeConst(0, 8)}),
          operation(NdOp::STORE, {}, {temporary(7), Low})});
  EXPECT_EQ(settle({releasing(), Caller}), (std::vector<bool>{true, false}));
}

TEST(ReturnContracts, AnOperationPassesOnOnlyTheBytesReadOfIt) {
  // After `setcc %al` the register holds a known byte below the seven the
  // call left.  Each case stores some bytes of what an operation makes of
  // it: the call's result is read exactly where the operation carries one
  // of its bytes into what is stored.
  const MedVar Eax = sized(temporary(4), 4), Out = temporary(5),
               Out4 = sized(temporary(5), 4), Stored = sized(temporary(6), 1);
  const MedOp ViewOfEax =
      operation(NdOp::SUBBYTES, Eax, {rax(2), MedVar::makeConst(0, 8)});
  struct Case {
    const char *Name;
    std::vector<MedOp> Ops;
    /// The operation's result and the byte of it stored.
    MedVar Made;
    uint64_t Byte;
    bool ReadsResult;
  };
  const MedVar Ones = MedVar::makeConst(~0xFFull, 8);
  const std::vector<Case> Cases = {
      {"copy", {operation(NdOp::COPY, Out, {rax(2)})}, Out, 0, false},
      {"copy", {operation(NdOp::COPY, Out, {rax(2)})}, Out, 1, true},
      {"not", {operation(NdOp::INT_NOT, Out, {rax(2)})}, Out, 0, false},
      {"not", {operation(NdOp::INT_NOT, Out, {rax(2)})}, Out, 1, true},
      // A zero extension adds bytes that read nothing.
      {"zext",
       {ViewOfEax, operation(NdOp::INT_ZEXT, Out, {Eax})},
       Out,
       0,
       false},
      {"zext",
       {ViewOfEax, operation(NdOp::INT_ZEXT, Out, {Eax})},
       Out,
       1,
       true},
      {"zext",
       {ViewOfEax, operation(NdOp::INT_ZEXT, Out, {Eax})},
       Out,
       5,
       false},
      // A sign extension repeats the top byte of its source above it.
      {"sext",
       {ViewOfEax, operation(NdOp::INT_SEXT, Out, {Eax})},
       Out,
       0,
       false},
      {"sext",
       {ViewOfEax, operation(NdOp::INT_SEXT, Out, {Eax})},
       Out,
       5,
       true},
      // The first operand is the high part: its low byte is the known one.
      {"concat",
       {ViewOfEax, operation(NdOp::CONCAT, Out, {Eax, sized(temporary(8), 4)})},
       Out,
       4,
       false},
      {"concat",
       {ViewOfEax, operation(NdOp::CONCAT, Out, {Eax, sized(temporary(8), 4)})},
       Out,
       5,
       true},
      // A carry runs upwards only.
      {"add",
       {ViewOfEax,
        operation(NdOp::INT_ADD, Out4, {Eax, MedVar::makeConst(1, 4)})},
       Out4,
       0,
       false},
      {"add",
       {ViewOfEax,
        operation(NdOp::INT_ADD, Out4, {Eax, MedVar::makeConst(1, 4)})},
       Out4,
       1,
       true},
      {"sub",
       {ViewOfEax,
        operation(NdOp::INT_SUB, Out4, {Eax, MedVar::makeConst(1, 4)})},
       Out4,
       0,
       false},
      {"sub",
       {ViewOfEax,
        operation(NdOp::INT_SUB, Out4, {Eax, MedVar::makeConst(1, 4)})},
       Out4,
       1,
       true},
      {"mult",
       {ViewOfEax,
        operation(NdOp::INT_MULT, Out4, {Eax, MedVar::makeConst(3, 4)})},
       Out4,
       0,
       false},
      {"mult",
       {ViewOfEax,
        operation(NdOp::INT_MULT, Out4, {Eax, MedVar::makeConst(3, 4)})},
       Out4,
       1,
       true},
      {"xor",
       {operation(NdOp::INT_XOR, Out, {rax(2), temporary(8)})},
       Out,
       0,
       false},
      {"xor",
       {operation(NdOp::INT_XOR, Out, {rax(2), temporary(8)})},
       Out,
       1,
       true},
      // A byte ORed with ones shows nothing of the other operand.
      {"or ones",
       {operation(NdOp::INT_OR, Out, {rax(2), Ones})},
       Out,
       1,
       false},
      {"or zero",
       {operation(NdOp::INT_OR, Out, {rax(2), MedVar::makeConst(0, 8)})},
       Out,
       1,
       true},
  };
  for (const Case &Each : Cases) {
    const MedFunc Caller = callerRunning(
        byteSetOverTheResult() + Each.Ops +
        std::vector<MedOp>{
            operation(NdOp::SUBBYTES, Stored,
                      {Each.Made, MedVar::makeConst(Each.Byte, 8)}),
            operation(NdOp::STORE, {}, {temporary(7), Stored})});
    EXPECT_EQ(settle({releasing(), Caller}),
              (std::vector<bool>{!Each.ReadsResult, false}))
        << Each.Name << " byte " << Each.Byte;
  }
}

TEST(ReturnContracts, AWordInsertedIntoAVectorReadsNoneOfItsOtherLanes) {
  // sqlite3ExprListDelete's caller: `call f; pinsrw $0, mem, %xmm0; ...;
  // movd %xmm0, mem`.  The insert keeps the other lanes of what the call
  // left in XMM0, and the store reads the inserted word's bytes alone.
  const MedVar Xmm = inRegister(x86reg::XMM0, 16, 3, 1);
  const MedVar Word = sized(temporary(1), 2), Rest = sized(temporary(2), 14),
               Inserted = sized(temporary(3), 16),
               Stored = sized(temporary(4), 2);
  const MedFunc Caller = function(
      CallerEntry,
      {block({operation(
                  NdOp::CALL, Xmm,
                  {MedVar::makeConst(CalleeEntry, 8,
                                     ConstantAddressProvenance::CodeAddress)}),
              operation(NdOp::SUBBYTES, Rest, {Xmm, MedVar::makeConst(2, 8)}),
              operation(NdOp::CONCAT, Inserted, {Rest, Word}),
              operation(NdOp::SUBBYTES, Stored,
                        {Inserted, MedVar::makeConst(0, 8)}),
              operation(NdOp::STORE, {}, {temporary(7), Stored}),
              returning(MedVar::makeConst(0, 8))})});
  const PipelineResult Result = settled({releasing(), Caller});
  EXPECT_TRUE(Result.MedFuncs[0].ReturnsNoValue);
  // That the callee returns no value says nothing of what it left in XMM0:
  // the insert still reads the register.
  const MedOp &Kept = Result.MedFuncs[1].Blocks[0].Ops[1];
  ASSERT_EQ(Kept.Opcode, NdOp::SUBBYTES);
  EXPECT_FALSE(Kept.Inputs[0].isConst());
}

TEST(ReturnContracts, AFunctionThatReturnsAFloatHandsBackNoInteger) {
  // sqlite3_column_double ends in sqlite3_mutex_leave and returns XMM0:
  // RAX is as the call left it at its return, which reads nothing.
  const auto Measuring = [] {
    return function(CallerEntry,
                    {block({callTo(CalleeEntry, 1), returning(rax(1))})});
  };
  MedFunc Inferred = Measuring();
  Inferred.ReturnType = NdType::makeFloat(8);
  EXPECT_EQ(settle({releasing(), Inferred}), (std::vector<bool>{true, false}));

  // A source signature and debug information say the same of theirs.
  MedFunc Hinted = Measuring();
  Hinted.SourceTypeHint.emplace();
  Hinted.SourceTypeHint->ReturnType = NdType::makeFloat(8);
  EXPECT_EQ(settle({releasing(), Hinted}), (std::vector<bool>{true, false}));
  DeclaringDebugContext Debug;
  Debug.Returns[CallerEntry] = NdType::makeFloat(8);
  EXPECT_EQ(settle({releasing(), Measuring()}, BinaryFormat::ELF, &Debug),
            (std::vector<bool>{true, false}));

  // One declared to return an integer reads what it hands back.
  Debug.Returns[CallerEntry] = NdType::makeInt(8);
  EXPECT_EQ(settle({releasing(), Measuring()}, BinaryFormat::ELF, &Debug),
            (std::vector<bool>{false, false}));

  // A target that may return a float in the integer register: read.
  BinaryImage Soft;
  Soft.Arch = Arch::ARM;
  Soft.Format = BinaryFormat::ELF;
  const TargetRegInfo &ARM = getTargetRegInfo(Soft.Arch);
  const auto R0 = [&](int Version) {
    MedVar Value = inRegister(ARM.IntReturnReg, 4, 0, Version);
    Value.TheArch = Soft.Arch;
    return Value;
  };
  MedVar Link = sized(temporary(9), 4);
  Link.TheArch = Soft.Arch;
  const MedOp Seed = operation(NdOp::COPY, R0(0), {R0(0)});
  MedFunc Callee = function(
      CalleeEntry,
      {block({Seed, operation(NdOp::COND_BR, {}, {temporary(8)})}, {}, {1, 2}),
       block({returning(Link)}, {0}),
       block({operation(NdOp::INDIR_CALL, R0(1), {temporary(5)}),
              returning(Link)},
             {0})});
  Callee.ReturnType = NdType::makeInt(4);
  MedFunc Caller = function(
      CallerEntry,
      {block({operation(
                  NdOp::CALL, R0(1),
                  {MedVar::makeConst(CalleeEntry, 4,
                                     ConstantAddressProvenance::CodeAddress)}),
              returning(Link)})});
  Caller.ReturnType = NdType::makeFloat(4);
  PipelineResult Result;
  Result.MedFuncs = {Callee, Caller};
  settleReturnContracts(Soft, Result);
  EXPECT_FALSE(Result.MedFuncs[0].ReturnsNoValue);
}

TEST(ReturnContracts, WhatSomethingUnseenMayReadIsRead) {
  // Memory is read through pointers, and a load or a division runs whatever
  // reads its result: neither lets a call's result go unread.
  const std::vector<std::pair<const char *, MedOp>> Cases = {
      {"a load", operation(NdOp::LOAD, temporary(2), {rax(1)})},
      {"a division",
       operation(NdOp::INT_DIV, temporary(2), {temporary(8), rax(1)})},
  };
  for (const auto &[Name, Op] : Cases)
    EXPECT_EQ(settle({releasing(), callerRunning({Op})}),
              (std::vector<bool>{false, false}))
        << Name;

  // A frame slot is memory: reading one byte of it by name leaves the rest
  // to whatever reads it through a pointer.
  MedVar Slot = temporary(3);
  Slot.Kind = MedVar::Stack;
  const MedVar Low = sized(temporary(4), 1);
  const MedFunc Spilling = callerRunning(
      byteSetOverTheResult() +
      std::vector<MedOp>{
          operation(NdOp::COPY, Slot, {rax(2)}),
          operation(NdOp::SUBBYTES, Low, {Slot, MedVar::makeConst(0, 8)}),
          operation(NdOp::STORE, {}, {temporary(7), Low})});
  EXPECT_EQ(settle({releasing(), Spilling}), (std::vector<bool>{false, false}));

  // The value an exception hands a merge is one of its arguments.
  PhiNode Handler;
  Handler.Output = temporary(4);
  Handler.Args = {{0, temporary(2)}};
  Handler.ExceptionalEntry = rax(1);
  MedBlock Handling =
      block({operation(NdOp::STORE, {}, {temporary(7), temporary(4)}),
             returning(MedVar::makeConst(0, 8))},
            {0});
  Handling.Phis.push_back(Handler);
  const MedFunc Catching = function(
      CallerEntry, {block({callTo(CalleeEntry, 1)}, {}, {1}), Handling});
  EXPECT_EQ(settle({releasing(), Catching}), (std::vector<bool>{false, false}));
}

TEST(ReturnContracts, AnotherRegisterIsReadWhereSomethingUnseenMayTakeIt) {
  // sqlite3WindowCodeInit: `call sqlite3ExprListDelete; pinsrw $0, mem,
  // %xmm0`.  The insert keeps the lanes the call left, and XMM0 then reaches
  // the function's end unread.  The function returns an integer and nothing
  // catches an exception in it, so nothing takes XMM0 from it.
  const MedVar Rdx = inRegister(x86reg::RDX, 8, 4, 1);
  const auto Leaving = [&] {
    return callerRunning({operation(NdOp::COPY, Rdx, {rax(1)})});
  };
  EXPECT_EQ(settle({releasing(), Leaving()}), (std::vector<bool>{true, false}));
  for (const TypeRef &Type : {NdType::makePtr(nullptr), NdType::makeVoid()}) {
    MedFunc Typed = Leaving();
    Typed.ReturnType = Type;
    EXPECT_EQ(settle({releasing(), Typed}), (std::vector<bool>{true, false}));
  }

  // A merge of the register that nothing reads is no more a reader.
  PhiNode Merge;
  Merge.Output = inRegister(x86reg::RDX, 8, 4, 2);
  Merge.Args = {{0, inRegister(x86reg::RDX, 8, 4, 0)}, {1, Rdx}};
  MedBlock Join = block({returning(MedVar::makeConst(0, 8))}, {0, 1});
  Join.Phis.push_back(Merge);
  const auto Merging = [&] {
    return function(
        CallerEntry,
        {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})}, {},
               {1, 2}),
         block({callTo(CalleeEntry, 1), operation(NdOp::COPY, Rdx, {rax(1)})},
               {0}, {2}),
         Join});
  };
  EXPECT_EQ(settle({releasing(), Merging()}), (std::vector<bool>{true, false}));

  // A caller takes the register from a function that returns a record of
  // registers, a floating-point or vector value, or nothing typed yet; an
  // exception handler lifted apart reads what the function held.
  const std::vector<std::pair<const char *, void (*)(MedFunc &)>> Unseen = {
      {"a record of registers",
       [](MedFunc &F) {
         F.MultiReturn = {{x86reg::RAX, 8, false}, {x86reg::RDX, 8, false}};
       }},
      {"an x87 result", [](MedFunc &F) { F.FPReturnViaX87 = true; }},
      {"an explicit x87 result",
       [](MedFunc &F) { F.ExplicitX87ReturnValue = true; }},
      {"a vector result", [](MedFunc &F) { F.ReturnsVectorRegister = true; }},
      {"an untyped result", [](MedFunc &F) { F.ReturnType = nullptr; }},
      {"a float result",
       [](MedFunc &F) { F.ReturnType = NdType::makeFloat(8); }},
      {"a source signature's float",
       [](MedFunc &F) {
         F.SourceTypeHint.emplace();
         F.SourceTypeHint->ReturnType = NdType::makeFloat(8);
       }},
      {"an exceptional edge",
       [](MedFunc &F) {
         F.Blocks.front().ExceptionalSuccs.push_back(
             {-1, 0x4000, ExceptionalEdgeKind::CxxCatch});
       }},
      {"an exceptional entry",
       [](MedFunc &F) {
         F.Blocks.front().ExceptionalPreds.push_back(
             {-1, 0x4000, ExceptionalEdgeKind::CxxCatch});
       }},
  };
  for (const auto &[Name, Change] : Unseen) {
    MedFunc Changed = Leaving(), Joined = Merging();
    Change(Changed);
    Change(Joined);
    EXPECT_FALSE(settle({releasing(), Changed})[0]) << Name;
    EXPECT_FALSE(settle({releasing(), Joined})[0]) << Name << " (merge)";
  }
}

TEST(ReturnContracts, TheUnreadResultOfARoutineDeclaredVoidReadsZero) {
  // `call _set_app_type; setne %al; mov %al, (%rbx)`: the routine is void by
  // its prototype, and the merge reads zero in place of what it left.
  MedFunc Routine = function(
      CalleeEntry,
      {block({seed(), operation(NdOp::COPY, rax(1), {MedVar::makeConst(7, 8)}),
              returning(rax(1))})});
  Routine.Name = "_set_app_type";
  const MedVar Low = sized(temporary(4), 1);
  const MedFunc Caller = callerRunning(
      byteSetOverTheResult() +
      std::vector<MedOp>{
          operation(NdOp::SUBBYTES, Low, {rax(2), MedVar::makeConst(0, 8)}),
          operation(NdOp::STORE, {}, {temporary(7), Low})});
  const PipelineResult Result = settled({Routine, Caller}, BinaryFormat::COFF);
  EXPECT_TRUE(Result.MedFuncs[0].ReturnsNoValue);
  const MedOp &Kept = Result.MedFuncs[1].Blocks[0].Ops[1];
  ASSERT_EQ(Kept.Opcode, NdOp::INT_AND);
  EXPECT_TRUE(Kept.Inputs[0].isConst() && Kept.Inputs[0].ConstVal == 0);
}

TEST(ReturnContracts,
     AParameterInTheReturnRegisterIsAValueForACallerThatReadsIt) {
  // Go passes its first argument in RAX.  runtime.compute0 writes through
  // its second and returns with RAX as it came: no result, unless a caller
  // reads one, as it does of a function that returns its argument.
  MedVar Argument = rax(0);
  Argument.Kind = MedVar::Param;
  MedFunc ByParameter = function(CalleeEntry, {block({returning(Argument)})});
  ByParameter.Params.push_back(Argument);
  MedFunc ByRegister =
      function(CalleeEntry, {block({seed(), returning(rax(0))})});
  ByRegister.Params.push_back(Argument);
  const MedFunc Reader = function(
      CallerEntry, {block({callTo(CalleeEntry, 1),
                           operation(NdOp::STORE, {}, {temporary(7), rax(1)}),
                           returning(MedVar::makeConst(0, 8))})});
  for (const MedFunc &Callee : {ByParameter, ByRegister}) {
    EXPECT_EQ(settle({Callee}), std::vector<bool>{true});
    EXPECT_EQ(settle({Callee, Reader}), (std::vector<bool>{false, false}));
  }

  // One that also writes the register hands the argument back as a value.
  MedFunc Writing =
      function(CalleeEntry,
               {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})},
                      {}, {1, 2}),
                block({returning(rax(0))}, {0}),
                block({operation(NdOp::INDIR_CALL, rax(1), {temporary(5)}),
                       returning(rax(1))},
                      {0})});
  Writing.Params.push_back(Argument);
  EXPECT_EQ(settle({Writing}), std::vector<bool>{false});
}

TEST(ReturnContracts, AnotherRegisterAsEnteredShowsNothing) {
  // `mov %rbx, %rax; ret` of an RBX the function never set leaves nothing
  // defined, but the register was written: beside a `return 1` the function
  // keeps its value, where a return that never wrote RAX would not.
  const MedVar Rbx = inRegister(x86reg::RBX, 8, 2, 0);
  const auto Beside = [](MedVar Entered) {
    return function(
        CalleeEntry,
        {block({seed(), operation(NdOp::COPY, Entered, {Entered}),
                operation(NdOp::COND_BR, {}, {temporary(9)})},
               {}, {1, 2}),
         block({returning(Entered)}, {0}),
         block({operation(NdOp::COPY, rax(2), {MedVar::makeConst(1, 8)}),
                returning(rax(2))},
               {0})});
  };
  EXPECT_EQ(settle({Beside(Rbx)}), std::vector<bool>{false});
  EXPECT_EQ(settle({Beside(rax(0))}), std::vector<bool>{true});
}

TEST(ReturnContracts, AReturnOfACopiedArgumentIsAValue) {
  // `mov %rdi, %rax; ret`: copy propagation left the RETURN reading RDI,
  // the argument, where the register holds it.
  MedVar Rdi = rax(0);
  Rdi.Id = 7;
  Rdi.RegOff = x86reg::RDI;
  MedFunc Func =
      function(CalleeEntry,
               {block({operation(NdOp::COPY, Rdi, {Rdi}), returning(Rdi)})});
  MedVar Argument = Rdi;
  Argument.Kind = MedVar::Param;
  Func.Params.push_back(Argument);
  EXPECT_EQ(settle({std::move(Func)}), std::vector<bool>{false});
}

/// RAX written by intrinsic \p Id with \p Inputs after it.
MedOp intrinsic(Intrinsic Id, std::vector<MedVar> Inputs = {}) {
  Inputs.insert(Inputs.begin(),
                MedVar::makeConst(static_cast<uint64_t>(Id), 2));
  return operation(NdOp::INTRINSIC, rax(1), std::move(Inputs));
}

TEST(ReturnContracts, ASystemRegisterReadIsAValue) {
  // `mov rax, cr3; ret` hands back the register it reads, though reading it
  // has side effects.
  EXPECT_EQ(settle({function(CalleeEntry, {block({intrinsic(Intrinsic::ReadCr3),
                                                  returning(rax(1))})})}),
            std::vector<bool>{false});
}

TEST(ReturnContracts, CheckedAArch64PointersRemainReturnValues) {
  const auto Pointer = MedVar::makeConst(0x1234, 8);
  const auto Modifier = MedVar::makeConst(0x5678, 8);
  const struct {
    Intrinsic Id;
    std::vector<MedVar> Inputs;
  } Cases[] = {
      {Intrinsic::Pacia, {Pointer, Modifier}},
      {Intrinsic::Pacib, {Pointer, Modifier}},
      {Intrinsic::Pacda, {Pointer, Modifier}},
      {Intrinsic::Pacdb, {Pointer, Modifier}},
      {Intrinsic::Autia, {Pointer, Modifier}},
      {Intrinsic::Autib, {Pointer, Modifier}},
      {Intrinsic::Autda, {Pointer, Modifier}},
      {Intrinsic::Autdb, {Pointer, Modifier}},
      {Intrinsic::Xpaci, {Pointer}},
      {Intrinsic::Xpacd, {Pointer}},
      {Intrinsic::A64_Pacga, {Pointer, Modifier}},
      {Intrinsic::A64_AuthBranch, {Pointer, MedVar::makeConst(0, 4), Modifier}},
      {Intrinsic::A64_Addpt, {Pointer, Modifier}},
      {Intrinsic::A64_Subpt, {Pointer, Modifier}},
      {Intrinsic::A64_Maddpt, {Pointer, Modifier, Pointer}},
      {Intrinsic::A64_Msubpt, {Pointer, Modifier, Pointer}},
      {Intrinsic::A64_Pacia2, {Pointer, Modifier, Pointer}},
      {Intrinsic::A64_Pacib2, {Pointer, Modifier, Pointer}},
      {Intrinsic::A64_Autia2, {Pointer, Modifier, Pointer}},
      {Intrinsic::A64_Autib2, {Pointer, Modifier, Pointer}},
      {Intrinsic::A64_AuthReturnIA2, {Pointer, Modifier, Pointer}},
      {Intrinsic::A64_AuthReturnIB2, {Pointer, Modifier, Pointer}},
  };
  for (const auto &Case : Cases) {
    SCOPED_TRACE(static_cast<unsigned>(Case.Id));
    for (bool Malformed : {false, true}) {
      MedOp Op = intrinsic(Case.Id, Case.Inputs);
      Op.Output.TheArch = Arch::AArch64;
      Op.Output.RegOff = 0; // AArch64 x0, the integer result register.
      if (Malformed)
        Op.Inputs[1].Size = 4;
      BinaryImage Image;
      Image.Arch = Arch::AArch64;
      Image.Format = BinaryFormat::MachO;
      PipelineResult Result;
      Result.MedFuncs = {
          function(CalleeEntry, {block({Op, returning(Op.Output)})})};
      settleReturnContracts(Image, Result);
      EXPECT_EQ(Result.MedFuncs.front().ReturnsNoValue, Malformed);
    }
  }
}

TEST(ReturnContracts, AArch64AtomicMemoryEffectsDefineReturnValues) {
  const MedVar Pointer = MedVar::makeConst(0x3000, 8);
  const MedVar Value = MedVar::makeConst(17, 8);
  const MedVar Width = MedVar::makeConst(8, 2);
  const MedVar Ordering = MedVar::makeConst(0, 1);
  struct Case {
    Intrinsic Id;
    uint16_t ResultBytes;
    std::vector<MedVar> Operands;
  };
  const Case Cases[] = {
      {Intrinsic::A64_Ldaxr, 8, {Pointer, Width}},
      {Intrinsic::A64_Stlxr, 4, {Value, Pointer, Width}},
      {Intrinsic::A64_AtomicAnd, 8, {Value, Pointer, Width, Ordering}},
  };
  for (const auto &Test : Cases) {
    SCOPED_TRACE(static_cast<unsigned>(Test.Id));
    for (bool Malformed : {false, true}) {
      BinaryImage Image;
      Image.Arch = Arch::AArch64;
      Image.Format = BinaryFormat::ELF;
      MedOp Op = intrinsic(Test.Id, Test.Operands);
      Op.Output.TheArch = Image.Arch;
      Op.Output.RegOff = getTargetRegInfo(Image.Arch).IntReturnReg;
      Op.Output.Size = Malformed ? 1 : Test.ResultBytes;
      PipelineResult Result;
      Result.MedFuncs = {
          function(CalleeEntry, {block({Op, returning(Op.Output)})})};
      settleReturnContracts(Image, Result);
      EXPECT_EQ(Result.MedFuncs.front().ReturnsNoValue, Malformed);
    }
  }
}

TEST(ReturnContracts, MipsScalarMemoryEffectsDoNotEraseTheirReturnValues) {
  for (Arch Target :
       {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    const unsigned Width = getTargetRegInfo(Target).FullRegWidth;
    for (auto Id : {Intrinsic::MIPSLwl, Intrinsic::MIPSLwr, Intrinsic::MIPSLdl,
                    Intrinsic::MIPSLdr, Intrinsic::MIPSUnpredictable}) {
      const unsigned Bytes =
          Id == Intrinsic::MIPSLdl || Id == Intrinsic::MIPSLdr ? 8 : 4;
      if (Bytes > Width)
        continue;
      for (bool Malformed : {false, true}) {
        MedOp Op = intrinsic(Id);
        Op.Output.TheArch = Target;
        Op.Output.RegOff = mipsreg::V0;
        Op.Output.Size = Id == Intrinsic::MIPSUnpredictable ? Width : Bytes;
        if (Id != Intrinsic::MIPSUnpredictable) {
          Op.addInput(MedVar::makeConst(0x3001, Width));
          Op.addInput(MedVar::makeConst(0, Bytes));
        }
        if (Malformed)
          Op.Output.Size = 1;
        BinaryImage Image;
        Image.Arch = Target;
        Image.Format = BinaryFormat::ELF;
        PipelineResult Result;
        Result.MedFuncs = {
            function(CalleeEntry, {block({Op, returning(Op.Output)})})};
        settleReturnContracts(Image, Result);
        EXPECT_EQ(Result.MedFuncs.front().ReturnsNoValue, Malformed);
      }
    }
  }
}

TEST(ReturnContracts, ValidatedX86SystemCompletionsRemainReturnValues) {
  const auto Constant = [](uint64_t Value, uint16_t Size) {
    return MedVar::makeConst(Value, Size);
  };
  struct Case {
    Intrinsic Id;
    uint16_t Width;
    std::vector<MedVar> Inputs;
  };
  const Case Cases[] = {
      {Intrinsic::Verr, 1, {Constant(0x23, 2)}},
      {Intrinsic::Verw, 1, {Constant(0x23, 2)}},
      {Intrinsic::Verr, 1, {Constant(0x3000, 8)}},
      {Intrinsic::Verw, 1, {Constant(0x3000, 8)}},
      {Intrinsic::Sldt, 2, {}},
      {Intrinsic::Sldt, 4, {}},
      {Intrinsic::Sldt, 8, {}},
      {Intrinsic::Str, 2, {}},
      {Intrinsic::Str, 4, {}},
      {Intrinsic::Str, 8, {}},
      {Intrinsic::Smsw, 2, {}},
      {Intrinsic::Smsw, 4, {}},
      {Intrinsic::Smsw, 8, {}},
      {Intrinsic::X86ReadPid, 8, {}},
      {Intrinsic::X86ReadFsBase, 8, {}},
      {Intrinsic::X86UserWait,
       1,
       {Constant(0, 4), Constant(1, 4), Constant(2, 4)}},
      {Intrinsic::X86LoadAccessRights, 16, {Constant(0x23, 2)}},
      {Intrinsic::X86ReadMsrList,
       8,
       {Constant(0x3000, 8), Constant(0x4000, 8), Constant(3, 8)}},
      {Intrinsic::X86WriteMsrList,
       8,
       {Constant(0x3000, 8), Constant(0x4000, 8), Constant(3, 8)}},
      {Intrinsic::VmxRead, 16, {Constant(0x4402, 8)}},
      {Intrinsic::VmxWrite, 2, {Constant(0x4402, 8), Constant(0, 8)}},
      {Intrinsic::X86MsrAccess,
       8,
       {Constant(static_cast<uint64_t>(X86MsrAccessKind::RdmsrVexImmediate), 1),
        Constant(0x10, 4)}},
  };
  for (const auto &C : Cases) {
    SCOPED_TRACE(static_cast<unsigned>(C.Id));
    MedOp Read = intrinsic(C.Id, C.Inputs);
    Read.Output = temporary(20);
    Read.Output.Size = C.Width;
    MedOp Project =
        C.Width < 8 ? operation(NdOp::INT_ZEXT, rax(1), {Read.Output})
        : C.Width > 8
            ? operation(NdOp::SUBBYTES, rax(1), {Read.Output, Constant(0, 4)})
            : operation(NdOp::COPY, rax(1), {Read.Output});
    EXPECT_EQ(settle({function(CalleeEntry,
                               {block({Read, Project, returning(rax(1))})})}),
              std::vector<bool>{false});
    // A fabricated extra argument invalidates the owned completion contract.
    Read.addInput(Constant(0, 8));
    EXPECT_EQ(settle({function(CalleeEntry,
                               {block({Read, Project, returning(rax(1))})})}),
              std::vector<bool>{true});
  }
  EXPECT_EQ(
      settle({function(CalleeEntry,
                       {block({intrinsic(Intrinsic::X86WriteMsrNonSerializing,
                                         {Constant(0x10, 4), Constant(1, 4),
                                          Constant(2, 4)}),
                               returning(rax(1))})})}),
      std::vector<bool>{true});
}

TEST(ReturnContracts, ASystemCallResultACallerReadsIsAValue) {
  // An ntdll stub returns its system call's NTSTATUS, which its caller
  // tests.
  MedFunc Stub =
      function(CalleeEntry, {block({intrinsic(Intrinsic::X64WindowsSyscall,
                                              {MedVar::makeConst(0x55, 8)}),
                                    returning(rax(1))})});
  MedFunc Caller = function(
      CallerEntry, {block({callTo(CalleeEntry, 1),
                           operation(NdOp::INT_ADD, rax(2),
                                     {rax(1), MedVar::makeConst(1, 8)}),
                           returning(rax(2))})});
  EXPECT_EQ(settle({std::move(Stub), std::move(Caller)}, BinaryFormat::COFF),
            (std::vector<bool>{false, false}));
}

TEST(ReturnContracts, ASystemCallResultNoCallerReadsIsNoValue) {
  // A system call writes its result whatever the function means: a wrapper
  // nothing reads the result of, as `void f(void) { exit_group(5); }`,
  // returns none.
  EXPECT_EQ(settle({function(CalleeEntry,
                             {block({intrinsic(Intrinsic::X64WindowsSyscall,
                                               {MedVar::makeConst(0x55, 8)}),
                                     returning(rax(1))})})},
                   BinaryFormat::COFF),
            std::vector<bool>{true});
}

TEST(ReturnContracts, AnInstructionRunForItsEffectIsNoValue) {
  // What the lift writes for a breakpoint is no result.
  EXPECT_EQ(settle({function(CalleeEntry, {block({intrinsic(Intrinsic::Int3),
                                                  returning(rax(1))})})}),
            std::vector<bool>{true});
}

/// One path hands back what a call to the function at 0x3000 left, the
/// other a constant.
MedFunc constantBesideACall() {
  return function(
      CalleeEntry,
      {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})}, {},
             {1, 2}),
       block({callTo(0x3000, 1), returning(rax(1))}, {0}),
       block({operation(NdOp::COPY, rax(2), {MedVar::makeConst(1, 8)}),
              returning(rax(2))},
             {0})});
}

TEST(ReturnContracts, AConstantIsADeliberateValue) {
  // A `return 1` beside the code after a call that does not return: that
  // path shows nothing of the function, and the constant is its value.
  MedOp Abort = callTo(0x3000, 1);
  Abort.DoesNotReturn = true;
  EXPECT_EQ(
      settle({function(
          CalleeEntry,
          {block({seed(), operation(NdOp::COND_BR, {}, {temporary(9)})}, {},
                 {1, 2}),
           block({Abort, returning(rax(1))}, {0}),
           block({operation(NdOp::COPY, rax(2), {MedVar::makeConst(1, 8)}),
                  returning(rax(2))},
                 {0})})}),
      std::vector<bool>{false});
}

TEST(ReturnContracts, ASelectOverSharedPhiGraphsKeepsItsDefinedResult) {
  const MedVar Condition = sized(temporary(5), 1);
  const auto Conditional = [&] {
    return operation(NdOp::COND_BR, {}, {Condition});
  };
  MedVar Left = Condition;
  MedVar Right = sized(temporary(6), 1);
  std::vector<MedBlock> Blocks = {
      block({operation(NdOp::INT_EQUAL, Left, {temporary(1), temporary(2)}),
             operation(NdOp::INT_NOTEQUAL, Right, {temporary(1), temporary(2)}),
             Conditional()},
            {}, {1, 2}),
      block({returning(MedVar::makeUnspecified(8, Arch::X64))}, {0}),
      block({}, {0})};
  // Each diamond produces two different PHIs from the same pair of
  // definitions. Every possible SELECT arm still comes from a comparison.
  constexpr int Diamonds = 24;
  for (int I = 0; I < Diamonds; ++I) {
    const int Id = 10 + 2 * I;
    const int L = static_cast<int>(Blocks.size());
    Blocks.back().Ops.push_back(Conditional());
    Blocks.back().Succs = {L, L + 1};
    Blocks.push_back(block({}, {L - 1}, {L + 2}));
    Blocks.push_back(block({}, {L - 1}, {L + 2}));
    MedBlock Join = block({}, {L, L + 1});
    const MedVar NextLeft = sized(temporary(Id), 1);
    const MedVar NextRight = sized(temporary(Id + 1), 1);
    Join.Phis.push_back({NextLeft, {{L, Left}, {L + 1, Right}}, std::nullopt});
    Join.Phis.push_back({NextRight, {{L, Right}, {L + 1, Left}}, std::nullopt});
    Left = NextLeft;
    Right = NextRight;
    Blocks.push_back(std::move(Join));
  }
  const MedVar Selected = sized(temporary(7), 1);
  Blocks.back().Ops = {
      operation(NdOp::SELECT, Selected, {Condition, Left, Right}),
      operation(NdOp::INT_ZEXT, rax(1), {Selected}), returning(rax(1))};
  EXPECT_EQ(settle({function(CalleeEntry, std::move(Blocks))}),
            std::vector<bool>{false});
}

TEST(ReturnContracts, ASelectTestDoesNotConsumeAnActualReturnValue) {
  const MedVar Comparison = sized(temporary(3), 1);
  const MedVar Expanded = temporary(4);
  const MedVar Opaque = temporary(5);
  const MedFunc F = function(
      CalleeEntry,
      {block({operation(NdOp::INT_EQUAL, Comparison,
                        {temporary(1), temporary(2)}),
              operation(NdOp::INT_ZEXT, Expanded, {Comparison}),
              operation(NdOp::COND_BR, {}, {Comparison})},
             {}, {1, 2}),
       block({operation(NdOp::SELECT, rax(1), {Comparison, Expanded, Opaque}),
              returning(rax(1))},
             {0}),
       block({operation(NdOp::COND_BR, {}, {Comparison})}, {0}, {3, 4}),
       block({operation(NdOp::COPY, rax(2), {Expanded}), returning(rax(2))},
             {2}),
       block({returning(MedVar::makeUnspecified(8, Arch::X64))}, {2})});
  // The SELECT's check and the COPY see Expanded at the same depth.
  // Its use in the SELECT must not hide the deliberate second return.
  EXPECT_EQ(settle({F}), std::vector<bool>{false});
}

TEST(ReturnContracts, AnIdlePollScratchViewCannotHideANarrowReturn) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto X0 = [&](int Version) {
    auto Reg = inRegister(TRI.IntReturnReg, TRI.FullRegWidth, 0, Version);
    Reg.TheArch = Image.Arch;
    return Reg;
  };
  const MedVar Scratch = X0(1);
  MedVar Address = temporary(1);
  Address.TheArch = Image.Arch;
  MedVar Test = sized(temporary(2), 4);
  Test.TheArch = Image.Arch;
  MedFunc F =
      function(CalleeEntry,
               {block({operation(NdOp::COND_BR, {}, {Address})}, {}, {1, 2}),
                block({returning(X0(0))}, {0}),
                block({operation(NdOp::LOAD, Scratch, {Address}),
                       operation(NdOp::LOAD, Test, {Scratch}),
                       operation(NdOp::COND_BR, {}, {Test})},
                      {0}, {3, 4}),
                block({}, {2}, {5}), block({}, {2}, {5}),
                block({returning(X0(2))}, {3, 4})});
  auto &Phi = F.Blocks.back().Phis.emplace_back(
      PhiNode{X0(2), {{3, Scratch}, {4, sized(Scratch, 4)}}, {}});
  const auto IsVoid = [&] {
    PipelineResult Probe;
    Probe.MedFuncs.push_back(F);
    return provesOmittedIdlePollReturnsNoValue(Image, Probe, nullptr);
  };
  EXPECT_FALSE(IsVoid());
  std::swap(Phi.Args.front(), Phi.Args.back());
  EXPECT_FALSE(IsVoid());
  Phi.Args.front().second = Scratch;
  EXPECT_TRUE(IsVoid());
}

TEST(ReturnContracts, AForwardingLoopNeedsAnOriginToProveVoid) {
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  auto Entry = inRegister(TRI.IntReturnReg, TRI.FullRegWidth, 0, 0);
  Entry.TheArch = Image.Arch;
  auto Loop = Entry;
  Loop.SSAVer = 1;
  MedVar Condition = sized(temporary(1), 1);
  Condition.TheArch = Image.Arch;
  const auto Check = operation(NdOp::COND_BR, {}, {Condition});
  MedFunc F =
      function(CalleeEntry,
               {block({Check}, {}, {1, 2}), block({returning(Entry)}, {0}),
                block({Check}, {0, 2}, {2, 3}), block({returning(Loop)}, {2})});
  auto &Phi =
      F.Blocks[2].Phis.emplace_back(PhiNode{Loop, {{0, Entry}, {2, Loop}}, {}});
  const auto IsVoid = [&] {
    PipelineResult Probe;
    Probe.MedFuncs.push_back(F);
    return provesOmittedIdlePollReturnsNoValue(Image, Probe, nullptr);
  };
  EXPECT_TRUE(IsVoid());

  // A recurrence alone supplies no origin to the join.
  Phi.Args.front().second = Loop;
  EXPECT_FALSE(IsVoid());
  Phi.Args.front().second = Entry;
  F.Blocks[2].ExceptionalPreds.push_back(
      {-1, 0x3000, ExceptionalEdgeKind::ItaniumCatchPad});
  EXPECT_FALSE(IsVoid());
}

TEST(ReturnContracts, AConstantBesideTheResultOfAFunctionThatReturnsNoneIsNot) {
  // sqlite3ExprAttachSubtrees: `mov $1, %eax` to store a height on one path
  // and `jmp sqlite3ExprDelete` on the other.  A function that means to
  // return a value does not hand back the result of one that returns none:
  // the constant is what the code happened to hold.
  const MedFunc Sink = function(0x3000, {block({seed(), returning(rax(0))})});
  EXPECT_EQ(settle({Sink, constantBesideACall()}),
            (std::vector<bool>{true, true}));

  // The result of a routine declared void shows the same.
  MedFunc Routine = function(
      0x3000,
      {block({seed(), operation(NdOp::COPY, rax(1), {MedVar::makeConst(7, 8)}),
              returning(rax(1))})});
  Routine.Name = "_set_app_type";
  EXPECT_EQ(settle({Routine, constantBesideACall()}, BinaryFormat::COFF),
            (std::vector<bool>{true, true}));
}

TEST(ReturnContracts, AConstantBesideAPathThatNeverWroteTheRegisterIsNoValue) {
  // sqlite3DeleteColumnNames: `xor %eax, %eax; mov %ax, 0x36(%r13)` on one
  // path and an early `ret` that never wrote RAX on another.  Compiled code
  // that means to return a value has no such path.
  EXPECT_EQ(
      settle({branching(CalleeEntry, operation(NdOp::COPY, rax(1),
                                               {MedVar::makeConst(0, 8)}))}),
      std::vector<bool>{true});
}

TEST(ReturnContracts, OnlyAProvenChoiceOfReturnValuesOutweighsABareReturn) {
  const auto C = [](uint64_t Value) { return MedVar::makeConst(Value, 8); };
  const auto Cond = [&](va_t Target, int Predicate) {
    return operation(NdOp::COND_BR, {}, {C(Target), temporary(Predicate)});
  };
  // The guard's false arm leaves RAX as it entered. The other arm chooses
  // between two blocks whose only effect is the integer they return.
  MedFunc F = function(
      CalleeEntry,
      {block({seed(), Cond(0x1020, 9)}, {}, {1, 2}),
       block({returning(rax(0))}, {0}), block({Cond(0x1040, 10)}, {0}, {3, 4}),
       block({returning(C(10))}, {2}),
       block({operation(NdOp::COPY, rax(1), {C(15)}), returning(rax(1))},
             {2})});
  for (auto &B : F.Blocks)
    B.StartAddr = CalleeEntry + 0x10 * B.Id;
  F.Blocks[2].Ops.back().Addr = 0x1024;
  auto IsVoid = [](const MedFunc &F) { return bool(settle({F}).front()); };
  EXPECT_FALSE(IsVoid(F));
  std::reverse(F.Blocks[2].Succs.begin(), F.Blocks[2].Succs.end());
  EXPECT_FALSE(IsVoid(F));

  MedFunc Same = F;
  Same.Blocks[3].Ops.back() = returning(C(15));
  EXPECT_TRUE(IsVoid(Same));
  MedFunc Narrow = F;
  Narrow.ReturnType = NdType::makeInt(1);
  Narrow.Blocks[3].Ops.back() = returning(C(0x10f));
  EXPECT_TRUE(IsVoid(Narrow));
  MedFunc Address = F;
  Address.Blocks[3].Ops.back().Inputs[0].Provenance =
      ConstantAddressProvenance::CodeAddress;
  EXPECT_TRUE(IsVoid(Address));
  MedFunc Store = F;
  auto &Ops = Store.Blocks[4].Ops;
  Ops.insert(Ops.end() - 1, operation(NdOp::STORE, {}, {temporary(7), rax(1)}));
  EXPECT_TRUE(IsVoid(Store));
  MedFunc Fixed = F;
  Fixed.Blocks[2].Ops.back().Inputs[1] = C(0);
  EXPECT_TRUE(IsVoid(Fixed));
  Fixed.Blocks[2].Ops.back().Inputs[1] = MedVar::makeUnspecified(1, Arch::X64);
  EXPECT_TRUE(IsVoid(Fixed));
  MedFunc Unreachable = F;
  Unreachable.Blocks[0].Ops.back() = operation(NdOp::BRANCH, {}, {C(0x1010)});
  Unreachable.Blocks[0].Succs = {1};
  Unreachable.Blocks[2].Preds.clear();
  EXPECT_TRUE(IsVoid(Unreachable));

  auto &Branch = F.Blocks[2].Ops.back();
  Branch = operation(NdOp::INDIR_BR, {}, {temporary(8)});
  Branch.Addr = 0x1024;
  EXPECT_TRUE(IsVoid(F));
  JumpTable &Table = F.JumpTables.emplace_back();
  Table.InsnAddr = Branch.Addr;
  Table.IndexDomainAuthenticated = true;
  Table.Targets = {0x1030, 0x1040};
  EXPECT_FALSE(IsVoid(F));
  ++Table.InsnAddr;
  EXPECT_TRUE(IsVoid(F));
  --Table.InsnAddr;
  Table.Targets = {0x1030, 0x1030};
  EXPECT_TRUE(IsVoid(F));
  Table.Targets.back() = 0x1040;
  Table.MutatedUnsafe = true;
  EXPECT_TRUE(IsVoid(F));
  Table.MutatedUnsafe = false;
  Table.AnalysisOnly = true;
  EXPECT_TRUE(IsVoid(F));
  Table.AnalysisOnly = false;
  Table.IndexDomainAuthenticated = false;
  EXPECT_TRUE(IsVoid(F));
  Table.IndexDomainAuthenticated = true;
  F.UnsafeIndirectBranchAddresses.insert(Branch.Addr);
  EXPECT_TRUE(IsVoid(F));
}

TEST(ReturnContracts, ASharedReturnTakesItsLiteralFromEachBranchArm) {
  const auto C = [](uint64_t Value) { return MedVar::makeConst(Value, 8); };
  const auto Jump = [&](int Id) {
    return operation(NdOp::BRANCH, {}, {C(CalleeEntry + 16 * Id)});
  };
  const auto Choose = [&](int Id, int Condition) {
    return operation(NdOp::COND_BR, {},
                     {C(CalleeEntry + 16 * Id), temporary(Condition)});
  };
  MedFunc F = function(
      CalleeEntry,
      {block({seed(), Choose(2, 9)}, {}, {1, 2}),
       block({returning(rax(0))}, {0}), block({Choose(4, 10)}, {0}, {3, 4}),
       block({operation(NdOp::COPY, rax(1), {C(10)}), Jump(5)}, {2}, {5}),
       block({operation(NdOp::COPY, rax(2), {C(15)})}, {2}, {5}),
       block({returning(rax(3))}, {3, 4})});
  for (auto &B : F.Blocks)
    B.StartAddr = CalleeEntry + 16 * B.Id;
  F.Blocks[5].Phis.push_back({rax(3), {{3, rax(1)}, {4, rax(2)}}, {}});
  auto IsVoid = [](const MedFunc &F) { return bool(settle({F}).front()); };
  EXPECT_FALSE(IsVoid(F));
  std::reverse(F.Blocks[5].Phis.front().Args.begin(),
               F.Blocks[5].Phis.front().Args.end());
  std::reverse(F.Blocks[2].Succs.begin(), F.Blocks[2].Succs.end());
  EXPECT_FALSE(IsVoid(F));

  MedFunc SingleExit = F;
  SingleExit.Blocks[1].Ops = {Jump(5)};
  SingleExit.Blocks[1].Succs = {5};
  SingleExit.Blocks[5].Preds.push_back(1);
  SingleExit.Blocks[5].Phis.front().Args.push_back({1, rax(0)});
  EXPECT_FALSE(IsVoid(SingleExit));

  MedFunc Folded = F;
  Folded.Blocks[5].Phis.front().Args = {{4, C(15)}, {3, C(10)}};
  EXPECT_FALSE(IsVoid(Folded));
  Folded.Blocks[3].Ops.front().Inputs[0] = C(0x10f);
  Folded.Blocks[5].Phis.front().Args.back().second = C(0x10f);
  Folded.ReturnType = NdType::makeInt(1);
  EXPECT_TRUE(IsVoid(Folded));

  MedFunc WrongArm = F;
  WrongArm.Blocks[5].Phis.front().Args = {{3, rax(2)}, {4, rax(1)}};
  EXPECT_TRUE(IsVoid(WrongArm));
  MedFunc Copies = F;
  Copies.Blocks[3].Ops = {operation(NdOp::COPY, temporary(14), {C(10)}),
                          operation(NdOp::COPY, rax(1), {temporary(14)}),
                          operation(NdOp::NOP, {}, {}), Jump(5)};
  EXPECT_FALSE(IsVoid(Copies));
  Copies.Blocks[3].Ops[1].Inputs[0] = temporary(15);
  EXPECT_TRUE(IsVoid(Copies));
  Copies.Blocks[3].Ops[1].Inputs[0] = sized(temporary(14), 4);
  EXPECT_TRUE(IsVoid(Copies));
  MedFunc Narrow = F;
  Narrow.Blocks[5].Phis.front().Args.back().second.Size = 4;
  EXPECT_TRUE(IsVoid(Narrow));
  Narrow = F;
  Narrow.Blocks[5].Phis.front().Output.Size = 4;
  EXPECT_TRUE(IsVoid(Narrow));
  const MedOp Store = operation(NdOp::STORE, {}, {temporary(11), rax(1)});
  MedFunc Effect = F;
  Effect.Blocks[3].Ops.insert(Effect.Blocks[3].Ops.begin() + 1, Store);
  EXPECT_TRUE(IsVoid(Effect));
  Effect = F;
  Effect.Blocks[5].Ops.insert(Effect.Blocks[5].Ops.begin(), Store);
  EXPECT_TRUE(IsVoid(Effect));
  MedFunc Exceptional = F;
  Exceptional.Blocks[5].Phis.front().ExceptionalEntry =
      MedVar::makeUnspecified(8, Arch::X64);
  EXPECT_TRUE(IsVoid(Exceptional));

  // The table must bind the arms that set the results at their common return.
  F.Blocks[2].Ops.back() = operation(NdOp::INDIR_BR, {}, {temporary(9)});
  F.Blocks[2].Ops.back().Addr = F.Blocks[2].StartAddr;
  JumpTable &Table = F.JumpTables.emplace_back();
  Table.InsnAddr = F.Blocks[2].StartAddr;
  Table.IndexDomainAuthenticated = true;
  Table.Targets = {F.Blocks[3].StartAddr, F.Blocks[4].StartAddr};
  EXPECT_FALSE(IsVoid(F));
  Table.Targets.back() = F.Blocks[5].StartAddr;
  EXPECT_TRUE(IsVoid(F));
}

TEST(ReturnContracts, NestedReturnsCompareOnlyBitsThatReachTheCaller) {
  const auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  const auto Choose = [&](int Id) {
    return operation(NdOp::COND_BR, {},
                     {C(CalleeEntry + 16 * Id), temporary(Id)});
  };
  MedFunc F = function(
      CalleeEntry,
      {block({seed(), Choose(2)}, {}, {1, 2}), block({}, {0}, {6}),
       block({Choose(4)}, {0}, {3, 4}),
       block({operation(NdOp::COPY, rax(1), {C(0x10a)})}, {2}, {5}),
       block({operation(NdOp::COPY, rax(2), {C(15)})}, {2}, {5}),
       block({operation(NdOp::INT_AND, rax(4), {rax(3), C(~0xff00ULL)})},
             {3, 4}, {6}),
       block({returning(rax(5))}, {1, 5})});
  for (auto &B : F.Blocks)
    B.StartAddr = CalleeEntry + 16 * B.Id;
  F.Blocks[5].Phis.push_back({rax(3), {{4, rax(2)}, {3, rax(1)}}, {}});
  F.Blocks[6].Phis.push_back({rax(5), {{5, rax(4)}, {1, rax(0)}}, {}});
  auto IsVoid = [&] { return bool(settle({F}).front()); };
  EXPECT_FALSE(IsVoid());
  F.Blocks[4].Ops.front().Inputs[0] = C(10);
  EXPECT_TRUE(IsVoid()); // The differing byte was overwritten.
  for (NdOp Opcode : {NdOp::INT_XOR, NdOp::INT_SUB}) {
    F.Blocks[5].Ops.front() = operation(Opcode, rax(4), {C(7), rax(3)});
    EXPECT_FALSE(IsVoid());
    F.ReturnType = NdType::makeInt(1);
    EXPECT_TRUE(IsVoid());
    F.ReturnType = NdType::makeInt(8);
  }
  F.Blocks[5].Ops.front() = operation(NdOp::INT_XOR, rax(4), {rax(3), rax(3)});
  EXPECT_TRUE(IsVoid()); // Both inputs change together and cancel.
  F.Blocks[5].Ops.front() = operation(NdOp::INT_ADD, rax(4), {rax(3), C(7)});
  EXPECT_FALSE(IsVoid());
  F.ReturnType = NdType::makeInt(1);
  EXPECT_TRUE(IsVoid()); // Addition preserves the equal low bytes.
  F.ReturnType = NdType::makeInt(8);
  F.Blocks[5].Phis.front().Args[0].second.Size = 1;
  EXPECT_TRUE(IsVoid()); // One incoming byte cannot establish the register.

  F.Blocks[5].Phis.front().Args[0].second = rax(2);
  const auto Pair = sized(temporary(12), 2);
  F.Blocks[3].Ops = {
      operation(NdOp::CONCAT, Pair,
                {MedVar::makeConst(0x62, 1), MedVar::makeConst(15, 1)}),
      operation(NdOp::CONCAT, rax(1), {MedVar::makeConst(0, 6), Pair})};
  EXPECT_FALSE(IsVoid()); // This arm supplied all bytes locally.
  F.Blocks[3].Ops.back().Inputs[0] = sized(temporary(13), 6);
  EXPECT_TRUE(IsVoid()); // The upper bytes have no source on this arm.
}

TEST(ReturnContracts, SharedShiftsProveOnlyObservableDifferences) {
  const auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  const auto Choose = [&](int Id) {
    return operation(NdOp::COND_BR, {},
                     {C(CalleeEntry + 16 * Id), temporary(Id)});
  };
  MedFunc F = function(
      CalleeEntry,
      {block({seed(), Choose(2)}, {}, {1, 2}), block({returning(rax(0))}, {0}),
       block({Choose(4)}, {0}, {3, 4}),
       block({operation(NdOp::COPY, rax(1), {C(0)})}, {2}, {5}),
       block({operation(NdOp::COPY, rax(2), {C(0)})}, {2}, {5}),
       block({}, {3, 4})});
  F.Blocks[5].Phis.push_back({rax(3), {{4, rax(2)}, {3, rax(1)}}, {}});
  auto Distinguishes = [&](NdOp Opcode, const MedVar &Count, uint64_t Delta,
                           uint64_t Mask) {
    F.Blocks[4].Ops.front().Inputs[0] = C(Delta);
    F.Blocks[5].Ops = {operation(Opcode, rax(4), {rax(3), Count}),
                       operation(NdOp::INT_AND, rax(5), {rax(4), C(Mask)}),
                       returning(rax(5))};
    return !settle({F}).front();
  };
  constexpr uint64_t Sign = uint64_t{1} << 63;
  EXPECT_TRUE(Distinguishes(NdOp::INT_LEFT, C(60), 8, Sign));
  EXPECT_FALSE(Distinguishes(NdOp::INT_LEFT, C(60), 16, UINT64_MAX));
  EXPECT_TRUE(Distinguishes(NdOp::INT_RIGHT, C(4), 16, 1));
  EXPECT_FALSE(Distinguishes(NdOp::INT_RIGHT, C(4), 15, UINT64_MAX));
  EXPECT_TRUE(Distinguishes(NdOp::INT_ASHR, C(7), Sign, Sign));
  EXPECT_FALSE(Distinguishes(NdOp::INT_ASHR, C(7), Sign >> 1, Sign));
  for (NdOp Opcode : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR}) {
    SCOPED_TRACE(static_cast<unsigned>(Opcode));
    EXPECT_TRUE(Distinguishes(Opcode, C(0), Sign, Sign));
    for (uint64_t Count : {uint64_t{64}, uint64_t{65}, UINT64_MAX})
      EXPECT_EQ(Distinguishes(Opcode, C(Count), Sign, 1),
                Opcode == NdOp::INT_ASHR);
    EXPECT_FALSE(Distinguishes(Opcode, temporary(9), Sign, UINT64_MAX));
    EXPECT_FALSE(Distinguishes(
        Opcode,
        MedVar::makeConst(1, 8, ConstantAddressProvenance::AddressFragment),
        Sign, UINT64_MAX));
    EXPECT_FALSE(
        Distinguishes(Opcode, MedVar::makeConst(256, 1), Sign, UINT64_MAX));
  }
  const auto Byte = sized(temporary(12), 1);
  for (NdOp Opcode : {NdOp::INT_ZEXT, NdOp::INT_SEXT}) {
    F.Blocks[5].Ops = {operation(NdOp::SUBBYTES, Byte, {rax(3), C(1)}),
                       operation(Opcode, rax(4), {Byte}),
                       operation(NdOp::INT_AND, rax(5), {rax(4), C(Sign)}),
                       returning(rax(5))};
    F.Blocks[4].Ops.front().Inputs[0] = C(0x8000);
    EXPECT_EQ(!settle({F}).front(), Opcode == NdOp::INT_SEXT);
    F.Blocks[4].Ops.front().Inputs[0] = C(0x4080);
    EXPECT_TRUE(settle({F}).front());
  }
}

TEST(ReturnContracts, VariableShiftsNeedDisjointObservedResults) {
  const auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  const auto Choose = [&](int Id) {
    return operation(NdOp::COND_BR, {},
                     {C(CalleeEntry + 16 * Id), temporary(Id)});
  };
  MedVar Count = temporary(9);
  Count.Kind = MedVar::Param;
  MedFunc F = function(
      CalleeEntry,
      {block({seed(), Choose(2)}, {}, {1, 2}), block({returning(rax(0))}, {0}),
       block({Choose(4)}, {0}, {3, 4}),
       block({operation(NdOp::COPY, rax(1), {C(0)})}, {2}, {5}),
       block({operation(NdOp::COPY, rax(2), {C(1)})}, {2}, {5}),
       block({}, {3, 4})});
  auto &Join = F.Blocks[5];
  Join.Phis.push_back({rax(3), {{4, rax(2)}, {3, rax(1)}}, {}});
  auto Kept = [&] { return !settle({F}).front(); };
  const auto Shift = [&](NdOp Opcode, MedVar N, uint64_t Observed) {
    Join.Ops = {operation(Opcode, rax(4), {rax(3), N}),
                operation(NdOp::INT_AND, rax(5), {rax(4), C(Observed)}),
                returning(rax(5))};
  };
  Shift(NdOp::INT_LEFT, Count, UINT64_MAX);
  EXPECT_FALSE(Kept()); // MedIR permits counts at and above the width.
  Shift(NdOp::INT_LEFT, temporary(10), UINT64_MAX);
  auto Mask = [&](uint64_t M) {
    return operation(NdOp::INT_AND, temporary(10), {Count, C(M)});
  };
  Join.Ops.insert(Join.Ops.begin(), Mask(63));
  EXPECT_TRUE(Kept());
  F.Blocks[4].Ops.front().Inputs[0] = C(2);
  EXPECT_FALSE(Kept()); // A shift by 63 also produces zero on this arm.
  F.Blocks[3].Ops.front().Inputs[0] = C(1);
  Join.Ops.front() = Mask(1);
  EXPECT_FALSE(Kept()); // Both arms can deliver two, using different counts.
  F.Blocks[3].Ops.front().Inputs[0] = C(0);
  Shift(NdOp::INT_RIGHT, temporary(10), 1);
  Join.Ops.insert(Join.Ops.begin(), Mask(2));
  F.Blocks[4].Ops.front().Inputs[0] = C(5);
  EXPECT_TRUE(Kept()); // Only counts zero and two are possible.
  Join.Ops.front() = Mask(3);
  EXPECT_FALSE(Kept());
  Shift(NdOp::INT_ASHR, Count, uint64_t{1} << 63);
  F.Blocks[4].Ops.front().Inputs[0] = C(UINT64_MAX);
  EXPECT_TRUE(Kept()); // Even an oversized shift repeats opposite signs.
  Join.Ops.front().Inputs[1] = MedVar::makeUnspecified(8, Arch::X64);
  EXPECT_FALSE(Kept());

  const auto RCX = [](int V) { return inRegister(x86reg::RCX, 8, 20, V); };
  F.Blocks[3].Ops = {operation(NdOp::COPY, rax(1), {C(1)}),
                     operation(NdOp::COPY, RCX(1), {C(0)})};
  F.Blocks[4].Ops = {operation(NdOp::COPY, rax(2), {C(2)}),
                     operation(NdOp::COPY, RCX(2), {C(1)})};
  Join.Phis.push_back({RCX(3), {{3, RCX(1)}, {4, RCX(2)}}, {}});
  Shift(NdOp::INT_LEFT, RCX(3), UINT64_MAX);
  EXPECT_TRUE(Kept()); // 1 << 0 and 2 << 1.
  const auto NamedInputs = Join.Phis.back().Args;
  Join.Phis.back().Args = {{4, C(1)}, {3, C(0)}};
  EXPECT_TRUE(Kept()); // The folded inputs match the retained count writes.
  Join.Phis.back().Args.front().second = C(2);
  EXPECT_FALSE(Kept()); // Distinct arithmetic results, but the edge writes one.
  Join.Phis.back().Args.front().second = C(1);
  std::swap(Join.Phis.back().Args[0].second, Join.Phis.back().Args[1].second);
  EXPECT_FALSE(Kept());
  Join.Phis.back().Args = NamedInputs;
  std::reverse(Join.Phis.back().Args.begin(), Join.Phis.back().Args.end());
  EXPECT_TRUE(Kept());
  std::swap(Join.Phis.back().Args[0].second, Join.Phis.back().Args[1].second);
  EXPECT_FALSE(Kept()); // The defining register writes are on the wrong edges.
  std::swap(Join.Phis.back().Args[0].second, Join.Phis.back().Args[1].second);
  std::swap(F.Blocks[3].Ops.back().Inputs[0], F.Blocks[4].Ops.back().Inputs[0]);
  EXPECT_FALSE(Kept()); // 1 << 1 and 2 << 0 both equal two.
  std::swap(F.Blocks[3].Ops.back().Inputs[0], F.Blocks[4].Ops.back().Inputs[0]);
  F.Blocks[3].Ops.push_back(
      operation(NdOp::STORE, {}, {temporary(11), RCX(1)}));
  EXPECT_FALSE(Kept()); // The shift cannot hide an observable store.
  F.Blocks[3].Ops.pop_back();
  for (uint64_t Register : {x86reg::RSP, x86reg::RBX}) {
    MedFunc Clobbered = F;
    Clobbered.Blocks[3].Ops.back().Output.RegOff = Register;
    Clobbered.Blocks[4].Ops.back().Output.RegOff = Register;
    Clobbered.Blocks[5].Ops.front().Inputs[1].RegOff = Register;
    auto &Phi = Clobbered.Blocks[5].Phis.back();
    Phi.Output.RegOff = Register;
    for (auto &[Id, In] : Phi.Args)
      In.RegOff = Register;
    EXPECT_TRUE(settle({Clobbered}).front());
  }
  Join.Phis.back().Args.pop_back();
  EXPECT_FALSE(Kept());
}

TEST(ReturnContracts, PairedShiftPathsCloseEveryBackedgeBeforeSelectingAValue) {
  const auto C = [](uint64_t N) { return MedVar::makeConst(N, 8); };
  const auto RCX = [](int V) { return inRegister(x86reg::RCX, 8, 20, V); };
  const auto Choose = [&](int Target, int Cond) {
    return operation(NdOp::COND_BR, {},
                     {C(CalleeEntry + 16 * Target), temporary(Cond)});
  };
  MedFunc F = function(
      CalleeEntry,
      {block({seed(), Choose(4, 11)}, {}, {1, 4}),
       block({Choose(3, 12)}, {0}, {2, 3}),
       block({operation(NdOp::COPY, rax(1), {C(1)}),
              operation(NdOp::COPY, RCX(1), {C(0)})},
             {1}, {5}),
       block({operation(NdOp::COPY, rax(2), {C(4)}),
              operation(NdOp::COPY, RCX(2), {C(1)})},
             {1}, {5}),
       block({returning(rax(0))}, {0}),
       block({Choose(7, 13)}, {2, 3, 6}, {6, 7}),
       block({operation(NdOp::INT_XOR, rax(4), {rax(3), C(2)}),
              operation(NdOp::INT_XOR, RCX(4), {RCX(3), C(2)})},
             {5}, {5}),
       block({operation(NdOp::INT_AND, temporary(14), {RCX(3), C(63)}),
              operation(NdOp::INT_LEFT, rax(5), {rax(3), temporary(14)}),
              returning(rax(5))},
             {5})});
  for (auto &B : F.Blocks)
    B.StartAddr = CalleeEntry + 16 * B.Id;
  auto ZeroFlag = inRegister(x86reg::ZF, 1, 21, 1);
  ZeroFlag.Kind = MedVar::Flag;
  F.Blocks[5].Ops.insert(
      F.Blocks[5].Ops.begin(),
      operation(NdOp::INT_EQUAL, ZeroFlag, {temporary(13), C(0)}));
  auto &Phis = F.Blocks[5].Phis;
  Phis.push_back({rax(3), {{3, rax(2)}, {6, rax(4)}, {2, rax(1)}}, {}});
  Phis.push_back({RCX(3), {{2, RCX(1)}, {3, RCX(2)}, {6, RCX(4)}}, {}});
  const auto IsVoid = [&] { return bool(settle({F}).front()); };
  EXPECT_FALSE(IsVoid()); // {1,12} and {8,48}, including zero iterations.
  {
    MedFunc Narrow = F;
    auto Low = temporary(19);
    Low.Size = 1;
    auto &Ops = Narrow.Blocks.back().Ops;
    Ops.back() = operation(NdOp::SUBBYTES, Low, {rax(5), C(0)});
    Ops.push_back(returning(Low));
    EXPECT_TRUE(settle({Narrow}).front());
    Narrow.ReturnType = NdType::makeInt(1);
    EXPECT_FALSE(settle({Narrow}).front());
  }
  {
    MedFunc Masked = F;
    Masked.Blocks[7].Ops.pop_back();
    Masked.Blocks[7].Succs = {8};
    auto &Exit = Masked.Blocks.emplace_back(block(
        {operation(NdOp::INT_AND, rax(6), {rax(5), C(7)}), returning(rax(6))},
        {7}));
    Exit.Id = 8;
    Exit.StartAddr = CalleeEntry + 16 * Exit.Id;
    EXPECT_FALSE(settle({Masked}).front()); // {1,4} and {0} at the return.
    Exit.Ops.front().Inputs[1] = C(3);
    EXPECT_TRUE(settle({Masked}).front()); // Both can return zero.
    Masked.Blocks[7].Ops.back().Output = temporary(20);
    Exit.Ops.front().Inputs = {rax(3), C(7)};
    EXPECT_TRUE(settle({Masked}).front()); // The shift no longer feeds it.
  }
  // One latch changes only the value and the other only the count. Both
  // must run before the changed count can make the two arms return six.
  {
    MedFunc TwoLatches = F;
    MedBlock First = F.Blocks[6], Second = First;
    First.Id = 8;
    Second.Id = 9;
    First.StartAddr = CalleeEntry + 16 * First.Id;
    Second.StartAddr = CalleeEntry + 16 * Second.Id;
    First.Preds = Second.Preds = {6};
    First.Ops[1] = operation(NdOp::COPY, RCX(4), {RCX(3)});
    Second.Ops[0] = operation(NdOp::COPY, rax(6), {rax(3)});
    Second.Ops[1].Output = RCX(6);
    Second.Ops[1].Inputs[1] = C(64);
    auto &Split = TwoLatches.Blocks[6];
    Split.Ops = {Choose(9, 16)};
    Split.Succs = {8, 9};
    auto &Head = TwoLatches.Blocks[5];
    Head.Preds = {2, 3, 8, 9};
    for (auto &P : Head.Phis) {
      for (auto &Arg : P.Args)
        if (Arg.first == 6)
          Arg.first = 8;
      P.Args.emplace_back(9, P.Output.RegOff == x86reg::RCX ? RCX(6) : rax(6));
    }
    TwoLatches.Blocks.push_back(std::move(First));
    TwoLatches.Blocks.push_back(std::move(Second));
    EXPECT_FALSE(settle({TwoLatches}).front());
    TwoLatches.Blocks.back().Ops[1].Inputs[1] = C(1);
    EXPECT_TRUE(settle({TwoLatches}).front());

    // The data can be initialized once before the split that sets the count.
    // Both latches still carry it. Toggling count bit zero allows a collision.
    auto &Choice = TwoLatches.Blocks[1];
    Choice.Ops.insert(Choice.Ops.begin(),
                      operation(NdOp::COPY, rax(9), {C(1)}));
    for (int Arm : {2, 3})
      TwoLatches.Blocks[Arm].Ops.erase(TwoLatches.Blocks[Arm].Ops.begin());
    for (auto &[Pred, In] : TwoLatches.Blocks[5].Phis.front().Args)
      if (Pred == 2 || Pred == 3)
        In = rax(9);
    EXPECT_TRUE(settle({TwoLatches}).front());
    TwoLatches.Blocks.back().Ops[1].Inputs[1] = C(4);
    EXPECT_FALSE(settle({TwoLatches}).front());
    const auto Always = sized(temporary(31), 1);
    Choice.Ops.insert(Choice.Ops.end() - 1,
                      operation(NdOp::INT_EQUAL, Always, {C(1), C(1)}));
    Choice.Ops.back().Inputs[1] = Always;
    EXPECT_TRUE(settle({TwoLatches}).front());
    Choice.Ops[Choice.Ops.size() - 2].Opcode = NdOp::INT_NOTEQUAL;
    EXPECT_TRUE(settle({TwoLatches}).front());
  }
  F.Blocks[6].Ops.back().Inputs[1] = C(1);
  EXPECT_TRUE(IsVoid()); // Both arms can return six after one lap.
  F.Blocks[6].Ops.back().Inputs[1] = C(2);
  std::reverse(Phis.begin(), Phis.end());
  EXPECT_FALSE(IsVoid());
  auto Original = Phis.front().Args;
  Phis.front().Args.pop_back();
  EXPECT_TRUE(IsVoid());
  Phis.front().Args = Original;
  F.Blocks[6].Ops.push_back(
      operation(NdOp::STORE, {}, {temporary(15), rax(4)}));
  EXPECT_TRUE(IsVoid());
  F.Blocks[6].Ops.pop_back();
  F.Blocks[6].Ops.back().Opcode = NdOp::INT_ADD;
  EXPECT_TRUE(
      IsVoid()); // An unfinished sequence of distinct states is no proof.

  // Both PHIs read the previous header on a backedge that swaps the values.
  // (0,2) becomes (2,0) and collides with (1,1). Sequential assignments
  // could instead make (2,2) and miss the collision.
  F.Blocks[2].Ops[0].Inputs[0] = C(0);
  F.Blocks[2].Ops[1].Inputs[0] = C(2);
  F.Blocks[3].Ops[0].Inputs[0] = C(1);
  F.Blocks[6].Ops.clear();
  for (auto &P : Phis)
    for (auto &[From, Value] : P.Args)
      if (From == 6)
        Value = P.Output.RegOff == x86reg::RCX ? rax(3) : RCX(3);
  EXPECT_TRUE(IsVoid());
  std::reverse(Phis.begin(), Phis.end());
  EXPECT_TRUE(IsVoid());
}

TEST(ReturnContracts, TheGuardMustExcludeAnUnwrittenCarrierOnItsOwnEdge) {
  const auto C = [](uint64_t N) { return MedVar::makeConst(N, 8); };
  const auto RDX = [](int V) { return inRegister(x86reg::RDX, 8, 20, V); };
  const auto RCX = [](int V) { return inRegister(x86reg::RCX, 8, 21, V); };
  const auto Branch = [&](int To, MedVar Condition) {
    return operation(NdOp::COND_BR, {}, {C(CalleeEntry + 16 * To), Condition});
  };
  MedFunc F = function(
      CalleeEntry,
      {block({seed(), Branch(4, temporary(11))}, {}, {1, 4}),
       block({Branch(3, temporary(12))}, {0}, {2, 3}),
       block({operation(NdOp::COPY, RDX(1), {C(129)}),
              operation(NdOp::COPY, RCX(1), {C(65)})},
             {1}, {5}),
       block({operation(NdOp::COPY, rax(1), {C(2)}),
              operation(NdOp::COPY, RCX(2), {C(0)})},
             {1}, {5}),
       block({returning(rax(0))}, {0}),
       block({operation(NdOp::INT_AND, temporary(13), {RCX(3), C(64)}),
              Branch(6, temporary(13))},
             {2, 3}, {7, 6}),
       block({operation(NdOp::COPY, rax(3), {RDX(2)})}, {5}, {7}),
       block({operation(NdOp::INT_AND, temporary(14), {RCX(3), C(63)}),
              operation(NdOp::INT_LEFT, rax(5), {rax(4), temporary(14)}),
              returning(rax(5))},
             {5, 6})});
  for (auto &B : F.Blocks)
    B.StartAddr = CalleeEntry + 16 * B.Id;
  F.Blocks[5].Phis = {{rax(2), {{2, rax(0)}, {3, rax(1)}}, {}},
                      {RDX(2), {{3, RDX(0)}, {2, RDX(1)}}, {}},
                      {RCX(3), {{3, RCX(2)}, {2, RCX(1)}}, {}}};
  F.Blocks[7].Phis = {{rax(4), {{6, rax(3)}, {5, rax(2)}}, {}}};
  const auto Fold = [](MedFunc &Body) {
    return return_contract::foldUnusedShiftCarriers(
        Body, getTargetRegInfo(Arch::X64), BinaryFormat::ELF);
  };
  MedFunc ReadsIncoming = F;
  ReadsIncoming.Blocks[2].Ops.back().Inputs[0] = C(1);
  Fold(ReadsIncoming);
  EXPECT_EQ(ReadsIncoming.Blocks[5].Phis[0].Args[0].second, rax(0));
  MedFunc ObservesScratch = F;
  ObservesScratch.Blocks[5].Ops.insert(
      ObservesScratch.Blocks[5].Ops.begin(),
      operation(NdOp::STORE, {}, {temporary(15), RDX(2)}));
  EXPECT_FALSE(Fold(ObservesScratch));

  MedFunc MissingEdge = F;
  MissingEdge.Blocks[5].Phis[1].Args.pop_back();
  EXPECT_FALSE(Fold(MissingEdge));

  // An unknown trip count admits both the immediate exit and another latch.
  // Flipping the selector on the latch makes an unwritten operand observable.
  MedFunc Loop = F;
  Loop.Blocks.push_back(block(Loop.Blocks[5].Ops, {5}, {7, 6}));
  Loop.Blocks.push_back(
      block({operation(NdOp::INT_XOR, RCX(4), {RCX(3), C(64)})}, {5}, {5}));
  for (int I : {8, 9}) {
    Loop.Blocks[I].Id = I;
    Loop.Blocks[I].StartAddr = CalleeEntry + 16 * I;
  }
  Loop.Blocks[5].Ops = {Branch(8, temporary(16))};
  Loop.Blocks[5].Succs = {8, 9};
  Loop.Blocks[5].Preds.push_back(9);
  Loop.Blocks[5].Phis[0].Args.emplace_back(9, rax(2));
  Loop.Blocks[5].Phis[1].Args.emplace_back(9, RDX(2));
  Loop.Blocks[5].Phis[2].Args.emplace_back(9, RCX(4));
  Loop.Blocks[6].Preds = {8};
  Loop.Blocks[7].Preds = {8, 6};
  Loop.Blocks[7].Phis[0].Args[1].first = 8;
  EXPECT_FALSE(Fold(Loop));
  Loop.Blocks[9].Ops[0].Inputs[1] = C(2);
  EXPECT_TRUE(Fold(Loop));
  EXPECT_TRUE(Fold(F));
  EXPECT_EQ(F.Blocks[5].Phis[0].Args[0].second, RDX(1));
  EXPECT_EQ(F.Blocks[5].Phis[1].Args[0].second, rax(1));
  EXPECT_FALSE(settle({F}).front());
}

TEST(ReturnContracts, LateReturnCopyChecksTheScratchRegisterOnItsOwnEdge) {
  const auto C = [](uint64_t N) { return MedVar::makeConst(N, 8); };
  const auto Byte = [](unsigned N) { return MedVar::makeConst(N, 1); };
  const auto RDX = [](int V) { return inRegister(x86reg::RDX, 8, 20, V); };
  const auto DH = [](int V) { return inRegister(x86reg::RDX + 1, 1, 21, V); };
  const auto RCX = [](int V) { return inRegister(x86reg::RCX, 8, 22, V); };
  const auto Choose = [&](int Target, int Cond) {
    return operation(NdOp::COND_BR, {},
                     {C(CalleeEntry + 16 * Target), temporary(Cond)});
  };
  MedFunc F = function(
      CalleeEntry,
      {block({seed(), Choose(4, 11)}, {}, {1, 4}),
       block({Choose(3, 12)}, {0}, {2, 3}), block({}, {1}, {5}),
       block({}, {1}, {5}), block({returning(rax(0))}, {0}),
       block({operation(NdOp::INT_ZEXT, temporary(13), {DH(1)}),
              operation(NdOp::INT_LEFT, RDX(2), {temporary(13), RCX(1)})},
             {2, 3}, {6}),
       block({operation(NdOp::INT_AND, rax(1), {RDX(2), C(511)}),
              returning(rax(1))},
             {5})});
  for (auto &B : F.Blocks)
    B.StartAddr = CalleeEntry + 16 * B.Id;
  auto &Phis = F.Blocks[5].Phis;
  Phis.push_back({DH(1), {{2, Byte(2)}, {3, Byte(129)}}, {}});
  Phis.push_back({RCX(1), {{3, C(1)}, {2, C(0)}}, {}});
  Phis.push_back({RDX(1), {{3, C(0x8100)}, {2, C(0x0200)}}, {}});
  const auto IsVoid = [&] { return bool(settle({F}).front()); };
  EXPECT_FALSE(IsVoid()); // No path has written RAX before the exit block.
  F.Blocks.back().Ops.front().Inputs[1] = C(255);
  EXPECT_TRUE(IsVoid());
  F.Blocks.back().Ops.front().Inputs[1] = C(511);
  std::reverse(Phis.begin(), Phis.end());
  EXPECT_FALSE(IsVoid());
  Phis.front().Args.front().second = C(0x8000);
  EXPECT_TRUE(IsVoid()); // The full RDX disagrees with DH on predecessor 3.
  Phis.front().Args.front().second = RDX(0);
  EXPECT_TRUE(
      IsVoid()); // An unknown full-register input cannot corroborate DH.
  Phis.front().Args.front().second = C(0x8100);
  Phis.back().Args.pop_back();
  EXPECT_TRUE(IsVoid());

  // Use RDX as the value and its high byte as the count. The byte is an
  // independent PHI after folding, but it still refers to the same register.
  F.Blocks[5].Ops.back().Inputs = {RDX(1), temporary(13)};
  F.Blocks.back().Ops.front().Inputs[1] = C(255);
  Phis = {{RDX(1), {{2, C(2)}, {3, C(257)}}, {}},
          {DH(1), {{3, Byte(1)}, {2, Byte(0)}}, {}}};
  EXPECT_TRUE(IsVoid()); // 2 and 514 both end in two.
  Phis.back().Args.front().second = Byte(0);
  EXPECT_TRUE(IsVoid()); // RDX on this edge actually contains 0x0101.
  Phis.front().Args.front().second = C(3);
  Phis.back().Args.front().second = Byte(1);
  EXPECT_FALSE(IsVoid()); // The low bytes are now three and two.
  const auto Saved = inRegister(x86reg::RBX, 8, 23, 1);
  Phis.front().Output = F.Blocks[5].Ops.back().Inputs[0] = Saved;
  EXPECT_TRUE(IsVoid()); // Folded constants cannot hide a callee-saved write.
}

TEST(ReturnContracts, SharedRegisterViewsNeedTheirOwnCompleteIncomingValue) {
  const auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  const auto Byte = [](unsigned V) { return MedVar::makeConst(V, 1); };
  const auto Choose = [&](int Id) {
    return operation(NdOp::COND_BR, {},
                     {C(CalleeEntry + 16 * Id), temporary(Id)});
  };
  for (const unsigned Offset : {0u, 1u}) {
    SCOPED_TRACE(Offset);
    const auto View = [Offset](int Version) {
      return inRegister(x86reg::RAX + Offset, 1, 11, Version);
    };
    const auto Left = Byte(Offset ? 0x23 : 0x1a);
    const auto Right = Byte(Offset ? 0x34 : 0x1b);
    auto Result = sized(temporary(12), 1);
    MedFunc F = function(
        CalleeEntry,
        {block({seed(), Choose(2)}, {}, {1, 2}),
         block({returning(rax(0))}, {0}), block({Choose(4)}, {0}, {3, 4}),
         block({operation(NdOp::COPY, rax(1), {C(0x231a)}),
                operation(NdOp::COPY, View(1), {Left})},
               {2}, {5}),
         block({operation(NdOp::COPY, rax(2), {C(0x341b)}),
                operation(NdOp::COPY, View(2), {Right})},
               {2}, {5}),
         block({operation(NdOp::INT_XOR, Result, {View(3), Byte(0xa5)}),
                operation(NdOp::INT_ZEXT, rax(4), {Result}), returning(rax(4))},
               {3, 4})});
    auto &Phis = F.Blocks[5].Phis;
    Phis.push_back({rax(3), {{3, rax(1)}, {4, rax(2)}}, {}});
    Phis.push_back({View(3), {{4, View(2)}, {3, View(1)}}, {}});
    auto IsVoid = [&] { return bool(settle({F}).front()); };
    EXPECT_FALSE(IsVoid());
    MedFunc Shifted = F;
    MedVar Count = sized(temporary(13), 1);
    Count.Kind = MedVar::Param;
    auto N = sized(temporary(14), 1);
    auto &ShiftOps = Shifted.Blocks[5].Ops;
    ShiftOps.front() = operation(NdOp::INT_LEFT, Result, {View(3), N});
    ShiftOps.insert(ShiftOps.begin(),
                    operation(NdOp::INT_AND, N, {Count, Byte(1)}));
    EXPECT_FALSE(settle({Shifted}).front());
    Shifted.Blocks[3].Ops.back().Inputs[0] = Byte(0xcc);
    EXPECT_TRUE(settle({Shifted}).front());
    std::reverse(Phis.begin(), Phis.end());
    EXPECT_FALSE(IsVoid());
    auto &Input = Phis.back().Args.front().second;
    Input = sized(rax(1), 1);
    EXPECT_TRUE(IsVoid());
    Input = rax(1);
    F.Blocks[3].Ops.back().Inputs[0] = Byte(0xcc);
    EXPECT_TRUE(
        IsVoid()); // The view and the full register disagree on this edge.
    F.Blocks[3].Ops.back().Inputs[0] = Left;
    std::swap(Phis.front().Args[0].second, Phis.front().Args[1].second);
    EXPECT_TRUE(IsVoid());
  }
}

TEST(ReturnContracts, AFunctionThatNeverReturnsReturnsNoValue) {
  MedOp Abort = callTo(0x3000, 1);
  Abort.DoesNotReturn = true;
  EXPECT_EQ(settle({function(CalleeEntry, {block({seed(), Abort})})}),
            std::vector<bool>{true});
}

TEST(ReturnContracts, MissingOrdinaryReturnsDoNotEraseExceptionalResults) {
  MedOp Throw = callTo(0x3000, 1);
  Throw.DoesNotReturn = true;
  MedFunc Parent = function(CalleeEntry, {block({seed(), Throw})});
  // The catch body and its parent continuation are not ordinary blocks in
  // this snapshot. Its physical no-return call can still dispatch to them.
  Parent.Blocks.front().ExceptionalSuccs.push_back(
      {-1, 0x4000, ExceptionalEdgeKind::CxxCatch});
  EXPECT_EQ(settle({Parent}, BinaryFormat::COFF), std::vector<bool>{false});

  MedFunc Unresolved = function(CalleeEntry, {block({seed()})});
  EXPECT_EQ(settle({Unresolved}), std::vector<bool>{false});

  // An independently proved termination still returns no value.
  Parent.Blocks.front().ExceptionalSuccs.clear();
  EXPECT_EQ(settle({Parent}, BinaryFormat::COFF), std::vector<bool>{true});
}

TEST(ReturnContracts, AWrapperOfADestructorReturnsNoValue) {
  // MSVC's destructor decoration declares no return type.  A function that
  // only hands back what the destructor left in RAX returns nothing; one
  // that computes with it returns a value.
  MedFunc Destructor =
      function(CalleeEntry, {block({seed(), returning(rax(0))})});
  Destructor.Name = "??1SC_DEVICE@@QEAA@XZ";
  const MedFunc Wrapper = function(
      CallerEntry, {block({callTo(CalleeEntry, 1), returning(rax(1))})});
  const MedFunc Computing =
      function(0x3000, {block({callTo(CalleeEntry, 1),
                               operation(NdOp::INT_ADD, rax(2),
                                         {rax(1), MedVar::makeConst(1, 8)}),
                               returning(rax(2))})});
  EXPECT_EQ(settle({std::move(Destructor), Wrapper, Computing}),
            (std::vector<bool>{true, true, false}));
}

TEST(ReturnContracts, ACallToARoutineDeclaredVoidHandsBackNoValue) {
  // A thunk that jumps to _set_app_type hands back what that routine, void
  // by its prototype, left in RAX, whatever its body seems to return. The
  // definition has the same contract and cannot expose that scratch value.
  MedFunc Routine = function(
      CalleeEntry,
      {block({seed(), operation(NdOp::COPY, rax(1), {MedVar::makeConst(7, 8)}),
              returning(rax(1))})});
  Routine.Name = "_set_app_type";
  const MedFunc Thunk = function(
      CallerEntry, {block({callTo(CalleeEntry, 1), returning(rax(1))})});
  EXPECT_EQ(settle({std::move(Routine), Thunk}, BinaryFormat::COFF),
            (std::vector<bool>{true, true}));
}

TEST(ReturnContracts, ARMBareReturnKeepsTheCallersWord) {
  enum class Shape {
    Bare,
    FrameHelper,
    Writes,
    PartialWrite,
    Calls,
    Truncated,
    DifferentTarget,
    Indirect,
    OtherLink
  };
  for (Shape S : {Shape::Bare, Shape::FrameHelper, Shape::Writes,
                  Shape::PartialWrite, Shape::Calls, Shape::Truncated,
                  Shape::DifferentTarget, Shape::Indirect, Shape::OtherLink}) {
    SCOPED_TRACE(static_cast<int>(S));
    BinaryImage Image;
    Image.Arch = Arch::ARM;
    Image.Format = BinaryFormat::COFF;
    Image.Bits = Bitness::Bits32;
    const auto &TRI = getTargetRegInfo(Image.Arch);
    MedVar Before = inRegister(TRI.IntReturnReg, 4, 1, 1);
    Before.TheArch = Arch::ARM;
    MedVar After = Before;
    ++After.SSAVer;
    const auto Target =
        S == Shape::DifferentTarget ? CalleeEntry + 4 : CalleeEntry;
    const NdOp Kind = S == Shape::Indirect ? NdOp::INDIR_CALL : NdOp::CALL;
    PipelineResult Result;
    auto &Body = Result.LowFuncs.emplace_back();
    Body.Entry = CalleeEntry;
    auto &Block = Body.Blocks.emplace_back();
    Block.StartAddr = Body.Entry;
    LowOp Set;
    Set.Opcode = NdOp::COPY;
    Set.Addr = Body.Entry;
    Set.Output = NdVar::reg(
        S == Shape::Writes ? TRI.IntReturnReg : TRI.ProgramCounter, 4);
    Set.addInput(NdVar::cst(Body.Entry + 4, 4));
    Block.Ops.push_back(Set);
    if (S == Shape::FrameHelper || S == Shape::PartialWrite ||
        S == Shape::Calls || S == Shape::Truncated) {
      LowOp Adjust;
      Adjust.Addr = Body.Entry;
      Adjust.Opcode = NdOp::INT_SUB;
      Adjust.Output = NdVar::reg(TRI.StackPointer, 4);
      Adjust.addInput(Adjust.Output);
      Adjust.addInput(NdVar::cst(4, 4));
      Block.Ops.push_back(Adjust);
      LowOp Store;
      Store.Addr = Body.Entry + 2;
      Store.Opcode = NdOp::STORE;
      Store.addInput(Adjust.Output);
      Store.addInput(NdVar::reg(TRI.LinkRegister, 4));
      Block.Ops.push_back(Store);
      if (S == Shape::PartialWrite) {
        Set.Output = NdVar::reg(TRI.IntReturnReg + 1, 1);
        Set.Inputs[0] = NdVar::cst(0, 1);
        Block.Ops.push_back(Set);
      }
      if (S == Shape::Calls) {
        LowOp Call;
        Call.Opcode = NdOp::CALL;
        Call.addInput(NdVar::cst(CallerEntry, 4));
        Block.Ops.push_back(Call);
      }
      if (S == Shape::Truncated)
        Body.TruncatedPathAddresses.push_back(Body.Entry + 2);
    }
    LowOp Ret;
    Ret.Opcode = NdOp::RETURN;
    Ret.Addr = Block.Ops.size() == 1 ? Body.Entry : Body.Entry + 4;
    Ret.addInput(NdVar::reg(
        S == Shape::OtherLink ? TRI.IntReturnReg : TRI.LinkRegister, 4));
    Block.Ops.push_back(Ret);
    Result.MedFuncs.push_back(function(
        CallerEntry,
        {block({operation(NdOp::COPY, Before, {MedVar::makeConst(7, 4)}),
                operation(Kind, After, {MedVar::makeConst(Target, 4)}),
                operation(NdOp::STORE, {}, {temporary(7), After})})}));
    keepCallersValueInReturnRegister(Image, Result);
    const auto &Ops = Result.MedFuncs[0].Blocks[0].Ops;
    ASSERT_EQ(Ops.size(), 3u);
    EXPECT_EQ(Ops[1].Opcode, Kind);
    const bool Kept = S == Shape::Bare || S == Shape::FrameHelper;
    EXPECT_EQ(Ops[1].Output.Size, Kept ? 0 : 4);
    EXPECT_EQ(Ops[2].Inputs[1], Kept ? Before : After);
  }
}

TEST(ReturnContracts, ARMLeafKeepsOnlyUnwrittenWordsAcrossEveryExit) {
  // The constructor in a protected range leaves its caller's selector in
  // R2. A filter helper returns through a stack pop with R0 unchanged.
  for (const uint64_t Register : {armreg::R0, armreg::R2})
    for (bool Write : {false, true}) {
      SCOPED_TRACE(Register);
      SCOPED_TRACE(Write);
      BinaryImage Image;
      Image.Arch = Arch::ARM;
      Image.Format = BinaryFormat::COFF;
      Image.Bits = Bitness::Bits32;
      PipelineResult Result;
      auto &Body = Result.LowFuncs.emplace_back();
      Body.Entry = CalleeEntry;
      Body.Blocks.resize(3);
      auto &Entry = Body.Blocks.front();
      Entry.StartAddr = Body.Entry;
      Entry.Succs = {1, 2};
      auto &Branch = Entry.Ops.emplace_back();
      Branch.Opcode = NdOp::COND_BR;
      Branch.addInput(NdVar::cst(CalleeEntry + 4, 4));
      Branch.addInput(NdVar::reg(armreg::ZFLAG, 1));
      for (int I : {1, 2}) {
        auto &Exit = Body.Blocks[I];
        Exit.StartAddr = CalleeEntry + 2 * I;
        Exit.Preds = {0};
        auto &Set = Exit.Ops.emplace_back();
        Set.Opcode = NdOp::COPY;
        Set.Output = NdVar::reg(Write && I == 2 ? Register : armreg::R1, 4);
        Set.addInput(NdVar::cst(0, 4));
        auto &Ret = Exit.Ops.emplace_back();
        Ret.Opcode = NdOp::RETURN;
        Ret.addInput(NdVar::reg(armreg::LR, 4));
      }

      MedVar Before = inRegister(Register, 4, 1, 1);
      Before.TheArch = Arch::ARM;
      MedVar After = Before;
      ++After.SSAVer;
      auto Call =
          operation(NdOp::CALL, Register == armreg::R0 ? After : MedVar{},
                    {MedVar::makeConst(CalleeEntry, 4)});
      Call.CallSiteId = 1;
      auto &Caller = Result.MedFuncs.emplace_back(function(
          CallerEntry,
          {block({operation(NdOp::COPY, Before, {MedVar::makeConst(7, 4)}),
                  Call, returning(After)})}));
      if (Register != armreg::R0)
        Caller.CallClobbers.push_back({After, Call.CallSiteId});
      keepCallersValueInReturnRegister(Image, Result);
      EXPECT_EQ(Caller.Blocks.front().Ops.back().Inputs[0],
                Write ? After : Before);
      EXPECT_EQ(Caller.CallClobbers.empty(), Register == armreg::R0 || !Write);
    }
}

TEST(ReturnContracts, AnAssignedThrowDoesNotNeedAFallthroughResult) {
  // Exception continuations can return even though this call never does.
  // The surrounding C++ scopes are installed after trailing return recovery.
  for (bool NoReturn : {false, true}) {
    MedVar Word = inRegister(armreg::R0, 4, 1, 1);
    Word.TheArch = Arch::ARM;
    auto Call =
        operation(NdOp::CALL, Word, {MedVar::makeConst(CalleeEntry, 4)});
    Call.Addr = CallerEntry;
    Call.DoesNotReturn = NoReturn;
    auto Caller = function(CallerEntry, {block({Call})});
    Caller.ReturnType = NdType::makeInt(4);
    Caller.Blocks.front().StartAddr = CallerEntry;
    auto High = MedToHighConverter().convert(Caller, Arch::ARM);
    ASSERT_FALSE(High.Body.empty());
    EXPECT_EQ(High.Body.back().Kind == StmtKind::Return, !NoReturn);
  }
}

TEST(ReturnContracts, WideResultDoesNotReuseAnUnreadCallClobber) {
  // A later void call owns the highest EAX version even when nobody
  // reads it back. Its otherwise unused EDX id is also reserved.
  auto Low = inRegister(x86reg::RAX, 4, 1, 1);
  Low.TheArch = Arch::X86;
  auto Call = operation(NdOp::CALL, Low, {MedVar::makeConst(CalleeEntry, 4)});
  Call.CallSiteId = 1;
  Call.Addr = CallerEntry;
  auto Later =
      operation(NdOp::CALL, {}, {MedVar::makeConst(CalleeEntry + 64, 4)});
  Later.CallSiteId = 2;
  Later.Addr = CallerEntry + 5;
  auto F = function(CallerEntry,
                    {block({Call, Later, operation(NdOp::RETURN, {}, {})})});
  auto Killed = Low;
  Killed.SSAVer = 2;
  auto High = inRegister(x86reg::RDX, 4, 2, 3);
  High.TheArch = Arch::X86;
  F.CallClobbers = {{Killed, 2}, {High, 2}};
  const std::set<va_t> Wide{CalleeEntry};
  modelCallWideIntReturn(F, Arch::X86, &Wide);
  const auto &Ops = F.Blocks.front().Ops;
  ASSERT_EQ(Ops.size(), 5u);
  EXPECT_EQ(Ops[0].Output.Size, 8u);
  EXPECT_GT(Ops[0].Output.Id, High.Id);
  ASSERT_EQ(Ops[1].Opcode, NdOp::SUBBYTES);
  EXPECT_EQ(Ops[1].Output.Id, Low.Id);
  EXPECT_NE(Ops[1].Output.SSAVer, Killed.SSAVer);
  ASSERT_EQ(Ops[2].Opcode, NdOp::SUBBYTES);
  EXPECT_EQ(Ops[2].Output.RegOff, x86reg::RDX);
  EXPECT_NE(Ops[2].Output.SSAVer, High.SSAVer);
  ASSERT_EQ(F.CallClobbers.size(), 2u);
  EXPECT_EQ(F.CallClobbers[0].Value, Killed);
  EXPECT_EQ(F.CallClobbers[1].Value, High);
}

TEST(ReturnContracts, AResultUsedByTheNextCallKeepsItsSsaDefinition) {
  // f(); consume(eax); ... loop. Dead phis after consume are not
  // evidence that f returned a pair. If f really does return a pair,
  // the explicit argument of consume must still name its low word.
  for (bool Wide : {false, true}) {
    SCOPED_TRACE(Wide);
    auto Low = inRegister(x86reg::RAX, 4, 1, 1);
    auto High = inRegister(x86reg::RDX, 4, 2, 2);
    Low.TheArch = High.TheArch = Arch::X86;
    auto Word = [](uint32_t N) { return MedVar::makeConst(N, 4); };
    auto Call = operation(NdOp::CALL, Low, {Word(CalleeEntry)});
    Call.Addr = CallerEntry;
    auto Consume = operation(NdOp::CALL, {}, {Word(CalleeEntry + 64), Low});
    Consume.Addr = CallerEntry + 5;
    auto F =
        function(CallerEntry,
                 {block({Call, Consume, operation(NdOp::BRANCH, {}, {Word(0)})},
                        {0}, {0})});
    auto &B = F.Blocks.front();
    for (auto Value : {Low, High}) {
      auto &Phi = B.Phis.emplace_back();
      Phi.Output = Value;
      Phi.Output.SSAVer += 2;
      Value.SSAVer += 4;
      Phi.Args = {{0, Value}};
    }
    const std::set<va_t> Known{CalleeEntry};
    modelCallWideIntReturn(F, Arch::X86, Wide ? &Known : nullptr);
    ASSERT_EQ(B.Ops.size(), Wide ? 5u : 3u);
    EXPECT_EQ(B.Ops[0].Output.Size, Wide ? 8u : 4u);
    EXPECT_EQ(B.Ops[Wide ? 3 : 1].Inputs[1], B.Ops[Wide ? 1 : 0].Output);
    EXPECT_EQ(B.Phis[0].Args.front().second.SSAVer, Low.SSAVer + 4);
    EXPECT_EQ(B.Phis[1].Args.front().second.SSAVer, High.SSAVer + 4);
  }
}

TEST(ReturnContracts, AResultLowWordReachesAJoinThroughASplitEdge) {
  // The low word is live on one arm only. The SSA edge block contains
  // no uses of its own and the join names the old call result.
  const std::set<va_t> Wide{CalleeEntry};
  for (bool Replace : {false, true}) {
    SCOPED_TRACE(Replace);
    auto Low = inRegister(armreg::R0, 4, 1, 1);
    Low.TheArch = Arch::ARM;
    auto Later = Low;
    Later.SSAVer = 2;
    auto Joined = Low;
    Joined.SSAVer = 3;
    auto Word = [](uint32_t N) { return MedVar::makeConst(N, 4); };
    auto Call = operation(NdOp::CALL, Low, {Word(CalleeEntry)});
    Call.Addr = CallerEntry;
    auto F = function(
        CallerEntry,
        {block({Call, operation(NdOp::COND_BR, {}, {Word(1), temporary(4)})},
               {}, {1, 2}),
         block({operation(NdOp::BRANCH, {}, {Word(3)})}, {0}, {3}),
         block({operation(NdOp::BRANCH, {}, {Word(3)})}, {0}, {3}),
         block({returning(Joined)}, {1, 2})});
    auto &Ops = F.Blocks[1].Ops;
    if (Replace)
      Ops.insert(Ops.begin(), operation(NdOp::COPY, Later, {Word(9)}));
    auto &Phi = F.Blocks[3].Phis.emplace_back();
    Phi.Output = Joined;
    Phi.Args = {{1, Replace ? Later : Low}, {2, Word(3)}};
    modelCallWideIntReturn(F, Arch::ARM, &Wide);
    const auto &Entry = F.Blocks.front().Ops;
    ASSERT_EQ(Entry.front().Output.Size, 8u);
    ASSERT_EQ(Entry[1].Opcode, NdOp::SUBBYTES);
    const auto &Incoming = F.Blocks[3].Phis.front().Args;
    EXPECT_EQ(Incoming[0].second, Replace ? Later : Entry[1].Output);
    EXPECT_EQ(Incoming[1].second, Word(3));
  }
}

static void checkPhysicalPairReads(Arch A, uint64_t LoReg, uint64_t HiReg,
                                   uint64_t SavedLo, uint64_t SavedHi) {
  // Saved incoming arguments may be copied back onto their entry SSA
  // names after a call. Reading saved registers supplies no result evidence.
  const std::set<va_t> Known;
  for (bool Physical : {false, true}) {
    auto Low = inRegister(LoReg, 4, 1, 1);
    auto High = inRegister(HiReg, 4, 2, 0);
    Low.TheArch = High.TheArch = A;
    auto Call = operation(NdOp::INDIR_CALL, Low, {temporary(5)});
    Call.Addr = CallerEntry;
    auto Add = operation(NdOp::INT_ADD, temporary(6), {Low, High});
    Add.Addr = CallerEntry + 2;
    auto Caller = function(CallerEntry, {block({Call, Add})});
    LowFunc Original;
    Original.Entry = CallerEntry;
    auto &Body = Original.Blocks.emplace_back();
    Body.StartAddr = CallerEntry;
    auto &Read = Body.Ops.emplace_back();
    Read.Addr = Add.Addr;
    Read.Opcode = NdOp::INT_ADD;
    Read.addInput(NdVar::reg(Physical ? LoReg : SavedLo, 4));
    Read.addInput(NdVar::reg(Physical ? HiReg : SavedHi, 4));
    modelCallWideIntReturn(Caller, A, &Known, &Original);
    EXPECT_EQ(Caller.Blocks.front().Ops.front().Output.Size, Physical ? 8 : 4);
    if (!Physical)
      EXPECT_EQ(Caller.Blocks.front().Ops.back().Inputs[1], High);
  }
}

TEST(ReturnContracts, AUniqueContinuationCanReadBothReturnWords) {
  enum class Path { Direct, Join, Exceptional, Clobbered };
  for (auto A : {Arch::RISCV32, Arch::MIPS32, Arch::MIPS32EL, Arch::PPC32,
                 Arch::PPC32LE}) {
    SCOPED_TRACE(getArchName(A));
    const auto &TRI = getTargetRegInfo(A);
    for (auto P :
         {Path::Direct, Path::Join, Path::Exceptional, Path::Clobbered}) {
      SCOPED_TRACE(static_cast<int>(P));
      auto First = inRegister(TRI.IntReturnReg, 4, 1, 1);
      auto Second = inRegister(TRI.IntReturnReg2, 4, 2, 0);
      First.TheArch = Second.TheArch = A;
      auto Word = [](uint32_t N) { return MedVar::makeConst(N, 4); };
      auto Call = operation(NdOp::CALL, First, {Word(CalleeEntry)});
      Call.Addr = CallerEntry;
      auto F = function(CallerEntry,
                        {block({Call}, {}, {1}),
                         block({operation(NdOp::STORE, {}, {Word(64), First}),
                                operation(NdOp::STORE, {}, {Word(68), Second})},
                               {0}, {})});
      auto &After = F.Blocks[1];
      if (P == Path::Join)
        After.Preds.push_back(2);
      if (P == Path::Exceptional)
        After.ExceptionalPreds.emplace_back(2, After.StartAddr);
      if (P == Path::Clobbered)
        After.Ops.insert(After.Ops.begin(),
                         operation(NdOp::COPY, Second, {Word(7)}));
      modelCallWideIntReturn(F, A, nullptr);
      const auto &Ops = F.Blocks[0].Ops;
      if (P != Path::Direct) {
        EXPECT_EQ(Ops.front().Output.Size, 4u);
        continue;
      }
      ASSERT_EQ(Ops.size(), 3u);
      EXPECT_EQ(Ops[0].Output.Size, 8u);
      for (unsigned I = 0; I < 2; ++I) {
        const auto &Read = Ops[I + 1];
        EXPECT_EQ(Read.Opcode, NdOp::SUBBYTES);
        EXPECT_EQ(Read.Inputs[1].ConstVal,
                  archLittleEndian(A) ? I * 4 : (1 - I) * 4);
        EXPECT_EQ(After.Ops[I].Inputs[1], Read.Output);
      }
    }
  }
}

TEST(ReturnContracts, AZeroExitCanSupplyTheUnwrittenSecondWord) {
  for (auto A : {Arch::RISCV32, Arch::ARM, Arch::PPC32, Arch::PPC32LE}) {
    SCOPED_TRACE(getArchName(A));
    const auto &TRI = getTargetRegInfo(A);
    auto In = inRegister(TRI.IntReturnReg2, 4, 2, 0);
    auto Out = In;
    Out.SSAVer = 1;
    auto First = inRegister(TRI.IntReturnReg, 4, 1, 1);
    auto Test = sized(temporary(3), 1);
    In.TheArch = Out.TheArch = First.TheArch = Test.TheArch = A;
    auto Word = [](uint32_t N) { return MedVar::makeConst(N, 4); };
    auto Low = operation(NdOp::COPY, First, {Word(7)});
    auto Ret = operation(NdOp::RETURN, {}, {});
    auto F = function(
        CallerEntry,
        {block({operation(NdOp::COPY, In, {In}),
                operation(NdOp::INT_EQUAL, Test, {In, Word(0)}),
                operation(NdOp::COND_BR, {}, {Word(CallerEntry + 16), Test})},
               {}, {1, 2}),
         block({operation(NdOp::COPY, Out, {Word(3)}), Ret}, {0}),
         block({Low, Ret}, {0})});
    for (auto &B : F.Blocks)
      B.StartAddr = CallerEntry + B.Id * 8;
    auto &Cmp = F.Blocks[0].Ops[1];
    auto &Exit = F.Blocks[2];
    auto Accepts = [&] { return returnsRegisterPairI64(F, TRI); };
    EXPECT_TRUE(Accepts());
    // Proving the second word is zero does not widen a projected first word.
    Exit.Ops.back().addInput(First);
    EXPECT_TRUE(Accepts());
    Exit.Ops.back().Inputs[0].Size = 1;
    EXPECT_FALSE(Accepts());
    Exit.Ops.back() = Ret;
    Cmp.Opcode = NdOp::INT_NOTEQUAL;
    EXPECT_FALSE(Accepts());
    F.Blocks[0].Ops.back().Inputs[0] = Word(CallerEntry + 8);
    EXPECT_TRUE(Accepts());
    Cmp.Inputs[1] = Word(1);
    EXPECT_FALSE(Accepts());
    Cmp.Inputs[1] = Word(0);
    Cmp.Inputs[0].Size = 1;
    EXPECT_FALSE(Accepts());
    Cmp.Inputs[0] = In;
    Exit.ExceptionalPreds.emplace_back(1, Exit.StartAddr);
    EXPECT_FALSE(Accepts());
    Exit.ExceptionalPreds.clear();
    Exit.Ops.insert(Exit.Ops.begin(), operation(NdOp::CALL, {}, {Word(42)}));
    EXPECT_FALSE(Accepts());
    Exit.Ops.erase(Exit.Ops.begin());
    F.Blocks[1].Ops.erase(F.Blocks[1].Ops.begin());
    EXPECT_FALSE(Accepts());
  }
}

TEST(ReturnContracts, ARMIndirectResultNeedsPhysicalPairReads) {
  checkPhysicalPairReads(Arch::ARM, armreg::R0, armreg::R1, armreg::R5,
                         armreg::R6);
}

TEST(ReturnContracts, I386IndirectResultNeedsPhysicalPairReads) {
  // The low word really is EAX, but EDX is a saved pointer read via ESI.
  checkPhysicalPairReads(Arch::X86, x86reg::RAX, x86reg::RDX, x86reg::RAX,
                         x86reg::RSI);
}

TEST(ReturnContracts, ARMPLTStubUsesItsRegisteredImportReturnContract) {
  // The final load through ip in an ARM PLT stub need not be a constant
  // slot in SSA. The loader has already matched the executable entry.
  for (bool Returns : {false, true}) {
    BinaryImage Image;
    Image.Arch = Arch::ARM;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits32;
    Image.Mode = InstructionMode::ARM;
    Segment Code;
    Code.VA = CallerEntry;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Code.Data.resize(12);
    Code.Size = Code.FileSz = Code.Data.size();
    Image.Segments.push_back(std::move(Code));
    Import Guard;
    Guard.Name = Returns ? "__cxa_guard_acquire" : "__cxa_guard_release";
    Guard.IATAddr = 0x4018;
    Image.Imports.push_back(Guard);
    Image.ImportStubIndices.emplace(CallerEntry, 0);
    ASSERT_NE(Image.findImportStubAt(CallerEntry), nullptr);
    MedVar R0 = inRegister(getTargetRegInfo(Arch::ARM).IntReturnReg, 4, 0, 1);
    R0.TheArch = Arch::ARM;
    PipelineResult Result;
    Result.MedFuncs = {function(
        CallerEntry, {block({operation(NdOp::INDIR_CALL, R0, {temporary(4)}),
                             returning(R0)})})};
    settleReturnContracts(Image, Result);
    EXPECT_EQ(Result.MedFuncs.front().ReturnsNoValue, !Returns);
  }
}

TEST(ReturnContracts, AnImportedTailDefinesOnlyItsDeclaredResult) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Segment Code;
  Code.VA = CalleeEntry;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data.resize(16);
  Code.Size = Code.FileSz = Code.Data.size();
  Image.Segments.push_back(std::move(Code));
  Import Finish;
  Finish.Name = "finish";
  Finish.IATAddr = 0x4018;
  Image.Imports.push_back(Finish);
  Image.ImportStubIndices.emplace(CalleeEntry, 0);
  ASSERT_NE(Image.findImportStubAt(CalleeEntry), nullptr);
  DeclaringDebugContext Debug;
  Debug.Prototypes["finish"] = NdType::makeInt(4, false);
  MedOp First = callTo(CalleeEntry, 1), Last = callTo(CalleeEntry, 2);
  First.IsTailCall = Last.IsTailCall = true;
  MedFunc Body = function(
      CallerEntry,
      {block({operation(NdOp::COND_BR, {}, {temporary(9)})}, {}, {1, 2}),
       block({First, returning(rax(1))}, {0}),
       block({Last, returning(rax(2))}, {0})});
  Body.CompleteLiftCoverage = true;
  auto Recover = [&](MedFunc F,
                     MedStackProjection P = MedStackProjection::Source,
                     bool WithCaller = false) {
    PipelineResult Result;
    Result.MedFuncs.push_back(std::move(F));
    if (WithCaller)
      Result.MedFuncs.push_back(function(
          0x3000, {block({callTo(CallerEntry, 1), returning(rax(1))})}));
    settleReturnContracts(Image, Result, &Debug, P);
    return std::move(Result.MedFuncs.front());
  };
  const auto Recovered = Recover(Body);
  ASSERT_TRUE(Recovered.ReturnType);
  EXPECT_EQ(Recovered.ReturnType->Size, 4u);
  EXPECT_FALSE(Recovered.ReturnType->IsSigned);
  EXPECT_EQ(Recovered.DefinedReturnBytes, 4u);
  EXPECT_FALSE(Recovered.ReturnsNoValue);
  EXPECT_EQ(Recover(Body, MedStackProjection::Machine).ReturnType->Size, 8u);
  EXPECT_EQ(Recover(Body, MedStackProjection::Source, true).ReturnType->Size,
            8u);

  MedFunc Mixed = Body;
  Mixed.Blocks[1].Ops.front().IsTailCall = false;
  EXPECT_EQ(Recover(Mixed).ReturnType->Size, 8u);
  Mixed.Blocks[1].Ops = {returning(MedVar::makeConst(1, 8))};
  EXPECT_EQ(Recover(Mixed).ReturnType->Size, 8u);
  Debug.Returns[CallerEntry] = NdType::makeInt(8);
  EXPECT_EQ(Recover(Body).ReturnType->Size, 8u);
  Debug.Returns.clear();
  Debug.Returns[CalleeEntry] = NdType::makeInt(8);
  EXPECT_EQ(Recover(Body).ReturnType->Size, 8u);
  Debug.Returns[CalleeEntry] = NdType::makeInt(4);
  EXPECT_EQ(Recover(Body).ReturnType->Size, 4u);
  EXPECT_TRUE(Recover(Body).ReturnType->IsSigned);
  Debug.Returns.clear();
  Debug.Prototypes.clear();
  EXPECT_EQ(Recover(Body).ReturnType->Size, 8u);
}

TEST(ReturnContracts, AStubOfAVoidImportReturnsNoValue) {
  // A PLT stub hands back what __cxa_finalize, void by its prototype, left
  // in RAX: `jmp *slot`, the slot bound to the import.
  constexpr va_t Slot = 0x4018;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Import Finalize;
  Finalize.Name = "__cxa_finalize";
  Finalize.IATAddr = Slot;
  Image.Imports.push_back(Finalize);
  PipelineResult Result;
  Result.MedFuncs = {function(
      CallerEntry,
      {block({operation(NdOp::LOAD, temporary(4), {MedVar::makeConst(Slot, 8)}),
              operation(NdOp::INDIR_CALL, rax(1), {temporary(4)}),
              returning(rax(1))})})};
  settleReturnContracts(Image, Result);
  EXPECT_TRUE(Result.MedFuncs.front().ReturnsNoValue);
}

TEST(ReturnContracts, ACallToAFunctionDeclaredVoidElsewhereHandsBackNoValue) {
  // A function decompiled alone tail-calls one the debug information, or
  // the prototype of its name, declares void: the C writers print a call
  // that returns nothing, and so the caller returns nothing either.
  const MedFunc Caller = function(
      CallerEntry, {block({callTo(CalleeEntry, 1), returning(rax(1))})});
  DeclaringDebugContext Debug;
  EXPECT_EQ(settle({Caller}, BinaryFormat::COFF, &Debug),
            std::vector<bool>{false});
  Debug.Returns[CalleeEntry] = NdType::makeVoid();
  EXPECT_EQ(settle({Caller}, BinaryFormat::COFF, &Debug),
            std::vector<bool>{true});
  // One declared to return a value hands it back.
  Debug.Returns[CalleeEntry] = NdType::makeInt(4);
  EXPECT_EQ(settle({Caller}, BinaryFormat::COFF, &Debug),
            std::vector<bool>{false});
}

TEST(ReturnContracts, AStubOfAnImportDeclaredVoidReturnsNoValue) {
  // The kernel's headers declare ExFreePool void; the libc tables know it
  // not.
  constexpr va_t Slot = 0x4018;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Import Free;
  Free.Name = "ExFreePool";
  Free.IATAddr = Slot;
  Image.Imports.push_back(Free);
  DeclaringDebugContext Debug;
  Debug.Prototypes["ExFreePool"] = NdType::makeVoid();
  PipelineResult Result;
  Result.MedFuncs = {function(
      CallerEntry,
      {block({operation(NdOp::LOAD, temporary(4), {MedVar::makeConst(Slot, 8)}),
              operation(NdOp::INDIR_CALL, rax(1), {temporary(4)}),
              returning(rax(1))})})};
  settleReturnContracts(Image, Result, &Debug);
  EXPECT_TRUE(Result.MedFuncs.front().ReturnsNoValue);
}

TEST(ReturnContracts, CopiedImportSlotsShareTheCallABIProvenance) {
  constexpr va_t Slot = 0x4018;
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO})
      for (unsigned Mutation = 0; Mutation < 6; ++Mutation) {
        SCOPED_TRACE(unsigned(Architecture));
        SCOPED_TRACE(unsigned(Format));
        SCOPED_TRACE(Mutation);
        BinaryImage Image;
        Image.Arch = Architecture;
        Image.Format = Format;
        const auto &Registers = getTargetRegInfo(Architecture);
        const auto Width = Registers.PointerSize;
        Import Entry;
        Entry.Name = "release_text";
        Entry.IATAddr = Slot;
        Image.Imports.push_back(Entry);
        DeclaringDebugContext Debug;
        Debug.Prototypes[Entry.Name] =
            Mutation == 5 ? NdType::makeInt(Width) : NdType::makeVoid();
        const auto Temporary = [&](int Id) {
          auto Value = temporary(Id);
          Value.TheArch = Architecture;
          Value.Size = Width;
          return Value;
        };
        auto Result = rax(1);
        Result.TheArch = Architecture;
        Result.RegOff = Registers.IntReturnReg;
        Result.Size = Width;
        const auto Address = Temporary(10);
        const auto Loaded = Temporary(11);
        const auto Target = Temporary(12);
        auto Load = operation(NdOp::LOAD, Loaded, {Address});
        if (Mutation == 4)
          Load.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
        std::vector<MedOp> Ops{
            operation(NdOp::COPY, Address,
                      {Mutation == 2 ? Temporary(13)
                                     : MedVar::makeConst(Slot, Width)}),
            Load,
            operation(NdOp::COPY, Target,
                      {Mutation == 1   ? MedVar::makeConst(Slot, Width)
                       : Mutation == 3 ? Target
                                       : Loaded}),
            operation(NdOp::INDIR_CALL, Result, {Target}), returning(Result)};
        PipelineResult Pipeline;
        Pipeline.MedFuncs = {function(CallerEntry, {block(std::move(Ops))})};
        settleReturnContracts(Image, Pipeline, &Debug);
        // An address copied before the load and the loaded callable copied
        // afterward retain the import. A numerically equal callable value,
        // dynamic address, cycle, segment override or nonvoid declaration
        // cannot acquire the void contract of that storage slot.
        EXPECT_EQ(Pipeline.MedFuncs.front().ReturnsNoValue, Mutation == 0);
      }
}

TEST(ReturnContracts, ADeclaredReturnTypeStays) {
  MedFunc Declared =
      function(CalleeEntry, {block({seed(), returning(rax(0))})});
  Declared.SourceTypeHint.emplace();
  EXPECT_EQ(settle({std::move(Declared)}), std::vector<bool>{false});
}

} // namespace

TEST(ReturnContract, PropagatedParametersOwnCompleteIntegerReturnValues) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    const auto &TRI = getTargetRegInfo(A);
    auto Value = temporary(0);
    Value.TheArch = A;
    Value.Kind = MedVar::Param;
    Value.Size = TRI.PointerSize;
    auto Return = returning(Value);
    EXPECT_EQ(hasPropagatedIntegerReturnValue(Return, A, TRI.PointerSize),
              TRI.ReturnOperandIsValue);
    // A parameter narrower than the result cannot prove its missing bytes.
    EXPECT_FALSE(hasPropagatedIntegerReturnValue(Return, A, Value.Size + 1));
    Return.Inputs[0].Id = -1;
    EXPECT_FALSE(hasPropagatedIntegerReturnValue(Return, A, Value.Size));
    Return = returning(Value);
    Return.Opcode = NdOp::COPY;
    EXPECT_FALSE(hasPropagatedIntegerReturnValue(Return, A, Value.Size));
    Return = returning(Value);
    Return.addInput(Value);
    EXPECT_FALSE(hasPropagatedIntegerReturnValue(Return, A, Value.Size));
    Value.Kind = MedVar::Reg;
    Value.RegOff = x86reg::RDI;
    Return = returning(Value);
    EXPECT_EQ(hasPropagatedIntegerReturnValue(Return, A, Value.Size),
              TRI.ReturnOperandIsValue);
    Return.Inputs[0].RegOff = TRI.IntReturnReg;
    EXPECT_FALSE(hasPropagatedIntegerReturnValue(Return, A, Value.Size));
  }
}

TEST(ReturnContract, IncomingRegisterNeedsAnEntryPathWithNoClobber) {
  MedFunc F = function(CalleeEntry, {block({}, {}, {1}), block({}, {0})});
  F.Blocks[0].StartAddr = F.Entry;
  auto Untouched = [&] {
    return registerUntouchedFromEntry(F, F.Blocks[1], x86reg::RAX, 8,
                                      Arch::X64);
  };
  EXPECT_TRUE(Untouched());
  F.Blocks[0].Ops = {operation(NdOp::SUBBYTES, sized(rax(1), 4),
                               {rax(0), MedVar::makeConst(0, 4)})};
  EXPECT_TRUE(Untouched());
  F.Blocks[0].Ops.front().Inputs[1] = temporary(11);
  EXPECT_FALSE(Untouched());
  F.Blocks[0].Ops = {callTo(0x3000, 1)};
  EXPECT_FALSE(Untouched());
  F.Blocks[0].Ops.clear();
  F.Blocks[0].Succs.clear();
  F.Blocks[1].Preds = F.Blocks[1].Succs = {1};
  EXPECT_FALSE(Untouched());
}

void runIntegerReturnSources(Arch Target, std::vector<uint8_t> Bytes,
                             const char *Oracle, const char *Preamble = "",
                             bool NoOpt = false, bool RequireDefined = false) {
  BinaryImage Image;
  Image.Arch = Target;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = getTargetRegInfo(Target).PointerSize == 4 ? Bitness::Bits32
                                                         : Bitness::Bits64;
  Image.Base = Image.Entry = CalleeEntry;
  Segment Code;
  Code.VA = CalleeEntry;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data = std::move(Bytes);
  Code.Size = Code.FileSz = Code.Data.size();
  auto Sym = Symbol::makeFunc(CalleeEntry, Code.Size);
  Sym.Name = "choose_result";
  Image.Symbols.push_back(std::move(Sym));
  Image.Segments.push_back(std::move(Code));
  PipelineOptions Options;
  Options.NoOpt = NoOpt;
  Options.EmitDumpOutput = false;
  Options.OnlyFunctionEntries = {CalleeEntry};
  CEmitterOptions COptions;
  COptions.TheArch = Image.Arch;
  COptions.Format = Image.Format;
  COptions.Image = &Image;
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    Options.LiftMode = LLVM;
    Options.SourceProjection = LLVM;
    llvm::LLVMContext Context;
    auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    std::string Source(Preamble);
    llvm::raw_string_ostream OS(Source);
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
      ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, OS, COptions));
    } else {
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, COptions));
    }
    OS.flush();
    if (RequireDefined) {
      EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
      source_call_execution_test::compileAndRun(Source + Oracle, {"-O0"});
    }
    source_call_execution_test::compileAndRun(Source + Oracle, {"-O2"});
  }
}

TEST(ReturnContract, AnOmittedWin64LoadProvesItsResultAndReceiver) {
  const auto Check = [](std::vector<uint8_t> Leaf, unsigned Width) {
    SCOPED_TRACE(testing::PrintToString(Leaf));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::COFF;
    Image.Base = Image.Entry = CallerEntry;
    Segment Code;
    Code.VA = CallerEntry;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    // Keep the same byte store for every callee. Only the callee can tell
    // whether the full result also fits a nonnegative signed 32-bit value.
    Code.Data = {0x53, 0x48, 0x83, 0xec, 0x20, // push rbx; sub rsp,32
                 0x48, 0x89, 0xd3,             // mov rbx,rdx
                 0xe8, 0x33, 0,    0,    0,    // call entry+64
                 0x88, 0x03,                   // mov [rbx],al
                 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3};
    Code.Data.resize(64, 0xcc);
    Code.Data.insert(Code.Data.end(), Leaf.begin(), Leaf.end());
    Code.Size = Code.FileSz = Code.Data.size();
    Image.Segments.push_back(std::move(Code));
    auto Caller = Symbol::makeFunc(CallerEntry);
    Caller.Name = "read_field";
    Image.Symbols.push_back(std::move(Caller));
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {CallerEntry};
    llvm::LLVMContext Context;
    auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.HighFuncs.size(), 1u);
    CEmitterOptions COptions;
    COptions.Format = Image.Format;
    COptions.TheArch = Image.Arch;
    COptions.Image = &Image;
    std::string C;
    llvm::raw_string_ostream OS(C);
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, COptions));
    OS.flush();
    ASSERT_EQ(C.find("extern int32_t sub_2040(void*)") != std::string::npos,
              Width != 0)
        << C;
    if (!Width)
      return;
    EXPECT_NE(C.find("read_field(void* arg0"), std::string::npos) << C;
    // Both values have the high bit of the loaded field set. Check the
    // full returned word independently of the caller's low-byte store.
    C += R"(
int32_t sub_2040(void *p) {
  const uint8_t *b = (const uint8_t *)p;
  return b[4] + (WIDTH == 2 ? 256 * b[5] : 0);
}
int main(void) {
  uint8_t bytes[6] = {0, 0, 0, 0, 0x81, 0xfe};
  uint8_t out = 0;
  uint64_t value = read_field(bytes, &out);
  return value != (WIDTH == 2 ? 0xfe81 : 0x81) || out != 0x81;
}
)";
    source_call_execution_test::compileAndRun(
        C, {Width == 2 ? "-DWIDTH=2" : "-DWIDTH=1"});
  };
  Check({0x0f, 0xb6, 0x41, 4, 0xc3}, 1);    // movzx eax,byte [rcx+4]
  Check({0x0f, 0xb7, 0x41, 4, 0xc3}, 2);    // movzx eax,word [rcx+4]
  Check({0x48, 0x8b, 0x41, 4, 0xc3}, 0);    // mov rax,[rcx+4]
  Check({0x0f, 0xb6, 0x42, 4, 0xc3}, 0);    // other base
  Check({0x0f, 0xb6, 0x04, 0x11, 0xc3}, 0); // indexed load
  Check({0x0f, 0xb6, 0x41, 4, 0x48, 0xf7, 0xd8, 0xc3}, 0); // neg rax
}

TEST(ReturnContract, BareAArch64ReturnKeepsTheIncomingIntegerArgument) {
  // cbnz w2,bare; cbz w1,ten; mov w0,#15; ret; ten: mov w0,#10; ret; bare: ret
  runIntegerReturnSources(Arch::AArch64,
                          {0xc2, 0x00, 0x00, 0x35, 0x61, 0x00, 0x00,
                           0x34, 0xe0, 0x01, 0x80, 0x52, 0xc0, 0x03,
                           0x5f, 0xd6, 0x40, 0x01, 0x80, 0x52, 0xc0,
                           0x03, 0x5f, 0xd6, 0xc0, 0x03, 0x5f, 0xd6},
                          R"(
int main(void) {
    uint64_t value = UINT64_C(0x1234567887654321);
    return (uint64_t)choose_result(value, 1, 1) != value ||
           choose_result(value, 0, 0) != 10 || choose_result(value, 1, 0) != 15;
}
)");
}

TEST(ReturnContract, SharedIntegerReturnTrapsOnlyOnTheUnwrittenEdge) {
  const char *Oracle = R"(
int main(void) {
    if (choose_result(0, 0) != 10 || choose_result(1, 0) != 15) return 1;
    expect_missing = 1;
    (void)choose_result(1, 1);
    return 2;
}
)";
  const char *Preamble =
      "#include <stdlib.h>\nstatic int expect_missing;\n"
      "#define __builtin_trap() _Exit(expect_missing ? 0 : 3)\n";
  // All three paths reach the final RET. Only the two MOVs define EAX.
  runIntegerReturnSources(Arch::X64, {0x85, 0xf6, 0x75, 0x10, 0x85, 0xff, 0x74,
                                      0x07, 0xb8, 0x0f, 0,    0,    0,    0xeb,
                                      0x05, 0xb8, 0x0a, 0,    0,    0,    0xc3},
                          Oracle, Preamble);
  // On MIPS64 the DADDIU arms share a JR and its empty delay slot. The
  // third arm executes its own JR without writing V0.
  runIntegerReturnSources(Arch::MIPS64EL,
                          {9,  0, 0xa0, 0x14, 0, 0, 0, 0, // bnez a1,bare; nop
                           4,  0, 0x80, 0x10, 0, 0, 0, 0, // beqz a0,ten; nop
                           15, 0, 2,    0x64,             // daddiu v0,zero,15
                           6,  0, 0,    0x10, 0, 0, 0, 0, // b done; nop
                           10, 0, 2,    0x64, // ten: daddiu v0,zero,10
                           3,  0, 0,    0x10, 0, 0, 0, 0,  // b done; nop
                           8,  0, 0xe0, 3,    0, 0, 0, 0,  // bare: jr ra; nop
                           8,  0, 0xe0, 3,    0, 0, 0, 0}, // done: jr ra; nop
                          Oracle, Preamble);
}

TEST(ReturnContract, NestedSharedReturnOverwritesOnlyAH) {
  runIntegerReturnSources(
      Arch::X64,
      {0x48, 0x83, 0xfe, 2,    0x74, 0x20,       // cmp rsi,2; je bare
       0x48, 0x83, 0xfe, 1,    0x74, 0x13,       // cmp rsi,1; je third
       0x48, 0x85, 0xff, 0x74, 7,                // test rdi,rdi; je ten
       0xb8, 15,   0,    0,    0,    0xeb, 0x10, // mov eax,15; jmp inner
       0xb8, 10,   0,    0,    0,    0xeb, 9,    // ten: mov eax,10; jmp inner
       0xb8, 31,   0,    0,    0,    0xeb, 6,    // third: mov eax,31; jmp done
       0xeb, 4,                                  // bare: jmp done
       0xb4, 0x62, 0xeb, 0,    0xc3}, // inner: mov ah,0x62; jmp done; ret
      R"(
int main(void) {
    return choose_result(0, 0) != 0x620a || choose_result(1, 0) != 0x620f ||
           choose_result(0, 1) != 31;
}
)");
}

TEST(ReturnContract, SharedX86ReturnUsesTheChangedRegisterView) {
  // The two MOVs write the whole register. A third path returns it unwritten.
  const std::vector<uint8_t> Arms = {
      0x48, 0x83, 0xfe, 2, 0x74, 0x14, // cmp rsi,2; je bare
      0x48, 0x83, 0xff, 0, 0x74, 7,    // cmp rdi,0; je left
      0xb8, 0x15, 3,    0, 0,    0xeb, 8,   0xb8,
      0x14, 2,    0,    0, 0xeb, 1,    0xc3}; // bare: ret
  auto Code = Arms;
  Code.insert(Code.end(), {0x34, 0xa5, 0xb4, 0x62, 0xc3}); // xor al; mov ah
  runIntegerReturnSources(Arch::X64, std::move(Code), R"(
int main(void) {
    return choose_result(0, 0) != 0x62b1 || choose_result(1, 0) != 0x62b0;
}
)");
  Code = Arms;
  Code.insert(Code.end(), {0x67, 0x8d, 0x40, 0xf9, 0xc3}); // lea eax,[eax-7]
  runIntegerReturnSources(Arch::X64, std::move(Code), R"(
int main(void) {
    return choose_result(0, 0) != 0x20d || choose_result(1, 0) != 0x30e;
}
)");
}

TEST(ReturnContract, SharedX86ReturnKeepsTheShiftedLowNibble) {
  runIntegerReturnSources(Arch::X64,
                          {0x48, 0x83, 0xfe, 2,
                           0x74, 0x14, // cmp rsi,2; je bare
                           0x48, 0x83, 0xff, 0,
                           0x74, 7, // cmp rdi,0; je left
                           0xb8, 0x23, 0x31, 0,
                           0,    0xeb, 8, // mov eax,0x3123; jmp shared
                           0xb8, 1,    0x21, 0,
                           0,    0xeb, 1, // left: mov eax,0x2101; jmp shared
                           0xc3, 0x48, 0xc1, 0xe0,
                           60,   0xc3}, // bare: ret; shared: shl rax,60; ret
                          R"(
int main(void) {
    return choose_result(0, 0) != UINT64_C(0x1000000000000000) ||
           choose_result(1, 0) != UINT64_C(0x3000000000000000);
}
)");
}

TEST(ReturnContract, SharedX86ShiftPairsCLWithItsOwnArm) {
  std::vector<uint8_t> Code = {
      0x48, 0x81, 0xfe, 1,    1,    0,  0, 0x74, 0x22, // mode 257 goes to bare
      0x48, 0x83, 0xff, 0,    0x74, 14,                // cmp rdi,0; je left
      0x48, 0xc7, 0xc0, 2,    0,    0,  0, 0xb9, 1,
      0,    0,    0,    0xeb, 15, // (rax,ecx)=(2,1)
      0x48, 0xc7, 0xc0, 1,    0,    0,  0, 0xb9, 0,
      0,    0,    0,    0xeb, 1,     // (rax,ecx)=(1,0)
      0xc3, 0x48, 0xd3, 0xe0, 0xc3}; // bare: ret; shl rax,cl; ret
  runIntegerReturnSources(Arch::X64, Code, R"(
int main(void) {
    return choose_result(0, 0) != 1 || choose_result(1, 0) != 4;
}
)");
  std::swap(Code[23], Code[37]); // Both paths now return two.
  runIntegerReturnSources(Arch::X64, std::move(Code), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0, 0)), void),
               "a colliding pair cannot establish a return value");
int main(void) { choose_result(1, 0); choose_result(0, 257); return 0; }
)");
}

TEST(ReturnContract, SharedX86ShiftUsesEveryEarlierCount) {
  std::vector<uint8_t> Code = {
      0x48, 0x81, 0xfe, 1,    1,    0,    0, 0x74, 44, // mode 257 goes to bare
      0x40, 0xf6, 0xc6, 1,    0x75, 7,                 // test sil,1; jne odd
      0xb9, 0,    0,    0,    0,    0xeb, 7,           // ecx=0; jmp select
      0xb9, 2,    0,    0,    0,    0xeb, 0,           // odd: ecx=2; jmp select
      0x48, 0x83, 0xff, 0,    0x74, 9, // select: test first argument
      0x48, 0xc7, 0xc0, 5,    0,    0,    0, 0xeb, 10, // rax=5; jmp shared
      0x48, 0xc7, 0xc0, 0,    0,    0,    0, 0xeb, 1,  // rax=0; jmp shared
      0xc3, 0x48, 0xd3, 0xe8, 0x83, 0xe0, 1, 0xc3};    // shr rax,cl; and eax,1
  runIntegerReturnSources(Arch::X64, Code, R"(
int main(void) {
    for (unsigned mode = 0; mode != 2; ++mode)
        if (choose_result(0, mode) != 0 || choose_result(1, mode) != 1)
            return 1;
    return 0;
}
)");
  Code[23] = 1; // The odd path now shifts the difference out of the low bit.
  runIntegerReturnSources(Arch::X64, std::move(Code), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0, 0)), void),
               "every earlier count must preserve an observable difference");
int main(void) { choose_result(1, 1); choose_result(0, 257); return 0; }
)");
}

TEST(ReturnContract, SharedX86VariableShiftCrossesTwoJoins) {
  const auto WithCounts = [](uint8_t Right, uint8_t Left, uint8_t Third) {
    return std::vector<uint8_t>{
        // cmp rsi,257; je bare; test esi,1; jnz third
        0x48, 0x81, 0xfe, 1, 1, 0, 0, 0x74, 42, 0xf7, 0xc6, 1, 0, 0, 0, 0x75,
        40,
        // cmp rdi,0; je left
        0x48, 0x83, 0xff, 0, 0x74, 14,
        // mov rax,2; mov ecx,Right; jmp inner
        0x48, 0xc7, 0xc0, 2, 0, 0, 0, 0xb9, Right, 0, 0, 0, 0xeb, 15,
        // left: mov rax,1; mov ecx,Left; jmp inner
        0x48, 0xc7, 0xc0, 1, 0, 0, 0, 0xb9, Left, 0, 0, 0, 0xeb, 1,
        // bare: ret; inner: and ecx,63; jmp done
        0xc3, 0x83, 0xe1, 63, 0xeb, 14,
        // third: mov rax,Third; mov ecx,0; jmp done
        0x48, 0xc7, 0xc0, Third, 0, 0, 0, 0xb9, 0, 0, 0, 0, 0xeb, 0,
        // done: shl rax,cl; ret
        0x48, 0xd3, 0xe0, 0xc3};
  };
  runIntegerReturnSources(Arch::X64, WithCounts(1, 0, 2), R"(
int main(void) {
    return choose_result(0,0)!=1 || choose_result(1,0)!=4 ||
           choose_result(0,1)!=2 || choose_result(1,1)!=2;
}
)");
  runIntegerReturnSources(Arch::X64, WithCounts(0, 1, 4), R"(
int main(void) {
    return choose_result(0,0)!=2 || choose_result(1,0)!=2 ||
           choose_result(0,1)!=4 || choose_result(1,1)!=4;
}
)");
  runIntegerReturnSources(Arch::X64, WithCounts(0, 1, 2), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "the inner and outer paths all produce two");
int main(void) { choose_result(1,0); choose_result(0,257); return 0; }
)");
}

TEST(ReturnContract, SharedX86ReturnObservesBothShiftDirectionsAfterTheJoin) {
  const auto WithMask = [](uint8_t HighByte, bool UseRDX) {
    const uint8_t Mov = UseRDX ? 0xc2 : 0xc0;
    const uint8_t Shl = UseRDX ? 0xe2 : 0xe0;
    const uint8_t Shr = UseRDX ? 0xea : 0xe8;
    std::vector<uint8_t> Code{
        // cmp rsi,257; je bare; test esi,8; jnz third
        0x48, 0x81, 0xfe, 1, 1, 0, 0, 0x74, 42, 0xf7, 0xc6, 8, 0, 0, 0, 0x75,
        35,
        // cmp rdi,0; je left
        0x48, 0x83, 0xff, 0, 0x74, 14,
        // Set (value,ecx) to (129,1) or (2,0) in the chosen registers.
        0x48, 0xc7, Mov, 129, 0, 0, 0, 0xb9, 1, 0, 0, 0, 0xeb, 24, 0x48, 0xc7,
        Mov, 2, 0, 0, 0, 0xb9, 0, 0, 0, 0, 0xeb, 10,
        // bare: ret; third: set value to two; jmp observe
        0xc3, 0x48, 0xc7, Mov, 2, 0, 0, 0, 0xeb, 18,
        // test esi,1; jnz right; shl value,cl; jmp observe
        0xf7, 0xc6, 1, 0, 0, 0, 0x75, 5, 0x48, 0xd3, Shl, 0xeb, 5,
        // right: shr value,cl; jmp observe
        0x48, 0xd3, Shr, 0xeb, 0};
    if (UseRDX)
      Code.insert(Code.end(), {0x89, 0xd0}); // observe: mov eax,edx
    Code.insert(Code.end(),
                {0x25, 0xff, HighByte, 0, 0, 0xc3}); // and eax,mask; ret
    return Code;
  };
  for (bool UseRDX : {false, true}) {
    SCOPED_TRACE(UseRDX);
    runIntegerReturnSources(Arch::X64, WithMask(1, UseRDX), R"(
int main(void) {
    return choose_result(0,0)!=2 || choose_result(0,1)!=2 ||
           choose_result(1,0)!=258 || choose_result(1,1)!=64 ||
           choose_result(1,8)!=2;
}
)");
    runIntegerReturnSources(Arch::X64, WithMask(0, UseRDX), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "the left shift can also return two after the byte mask");
int main(void) { choose_result(1,0); choose_result(0,257); return 0; }
)");
  }
}

TEST(ReturnContract, I386LoopReusesTheCounterRegisterForTheFinalResult) {
  const auto WithMask = [](uint8_t Mask) {
    return std::vector<uint8_t>{
        // mode 257 returns directly; mode bit three selects a literal zero.
        0x81, 0x7c, 0x24, 8, 1, 1, 0, 0, 0x74, 48, 0xf7, 0x44, 0x24, 8, 8, 0, 0,
        0, 0x75, 39,
        // eax = mode & 3; select the (edx,ecx) pair by the first argument.
        0x8b, 0x44, 0x24, 8, 0x83, 0xe0, 3, 0x83, 0x7c, 0x24, 4, 0, 0x74, 12,
        0xba, 4, 0, 0, 0, 0xb9, 1, 0, 0, 0, 0xeb, 20, 0xba, 1, 0, 0, 0, 0xb9, 0,
        0, 0, 0, 0xeb, 8,
        // bare: ret; third: mov edx,0; jmp observe
        0xc3, 0xba, 0, 0, 0, 0, 0xeb, 19,
        // head: test eax,eax; jz shift; xor edx,2; xor ecx,2; sub eax,1; jmp
        // head
        0x85, 0xc0, 0x74, 11, 0x83, 0xf2, 2, 0x83, 0xf1, 2, 0x83, 0xe8, 1, 0xeb,
        0xf1,
        // shift: shl edx,cl; jmp observe; observe: mov eax,edx; and eax,mask;
        // ret
        0xd3, 0xe2, 0xeb, 0, 0x89, 0xd0, 0x83, 0xe0, Mask, 0xc3};
  };
  runIntegerReturnSources(Arch::X86, WithMask(7), R"(
int main(void) {
    for (unsigned n = 0; n < 4; ++n)
        if (choose_result(0,n) != (n % 2 ? 4 : 1) || choose_result(1,n) != 0)
            return 1;
    return choose_result(0,8) != 0;
}
)");
  runIntegerReturnSources(Arch::X86, WithMask(3), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "both input paths can return zero after one trip");
int main(void) { choose_result(0,1); choose_result(1,257); return 0; }
)");
}

TEST(ReturnContract, X64SharedShiftPairsTheWordAndItsZeroExtendedRegister) {
  const auto WithMask = [](uint8_t HighByte) {
    return std::vector<uint8_t>{
        // cmp esi,257; je bare; test rdi,rdi; je direct
        0x81, 0xfe, 1, 1, 0, 0, 0x74, 0x1e, 0x48, 0x85, 0xff, 0x74, 0x0d,
        // mov r11d,129; mov ecx,65; jmp pick
        0x41, 0xbb, 129, 0, 0, 0, 0xb9, 65, 0, 0, 0, 0xeb, 13,
        // direct: mov eax,2; mov ecx,0; jmp pick; bare: ret
        0xb8, 2, 0, 0, 0, 0xb9, 0, 0, 0, 0, 0xeb, 1, 0xc3,
        // pick: test ecx,64; jz shift; mov eax,r11d; jmp shift
        0xf7, 0xc1, 64, 0, 0, 0, 0x74, 5, 0x44, 0x89, 0xd8, 0xeb, 0,
        // shift: shl eax,cl; and eax,mask; ret
        0xd3, 0xe0, 0x25, 255, HighByte, 0, 0, 0xc3};
  };
  runIntegerReturnSources(Arch::X64, WithMask(1), R"(
int main(void) { return choose_result(0,0)!=2 || choose_result(1,0)!=258; }
)");
  runIntegerReturnSources(Arch::X64, WithMask(0), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "both low bytes are two");
int main(void) { choose_result(0,0); choose_result(1,0); return 0; }
)");
}

TEST(ReturnContract, TwoLatchesKeepTheWrittenByteInTheShiftedRegister) {
  const auto Code = [](uint8_t Upper, bool ReadByte, bool UseCount = false) {
    std::vector<uint8_t> Bytes = {
        // Mode 257 takes a bare return. The two entries set R11 and select
        // a shift count of zero or one.
        0x81, 0xfe, 1, 1, 0, 0, 0x74, 0x22, 0x41, 0x89, 0xf0, 0x48, 0x85, 0xff,
        0x74, 0x0d, 0x41, 0xbb, static_cast<uint8_t>(UseCount ? 2 : 4), Upper,
        0, 0, 0xb9, 1, 0, 0, 0, 0xeb, 0x0e, 0x41, 0xbb, 1, 1, 0, 0, 0xb9, 0, 0,
        0, 0, 0xeb, 1, 0xc3,
        // Stop at zero or one. An odd trip updates R11B. An even
        // trip XORs ECX with one. Each latch shifts the schedule right.
        0x45, 0x85, 0xc0, 0x74, 0x20, 0x41, 0x83, 0xf8, 1, 0x74, 0x1a, 0x41,
        0xf7, 0xc0, 1, 0, 0, 0, 0x74, 9};
    if (UseCount)
      Bytes.insert(Bytes.end(), {0x41, 0x30, 0xcb, 0x90}); // xor r11b,cl; nop
    else
      Bytes.insert(Bytes.end(), {0x41, 0x80, 0xf3, 2}); // xor r11b,2
    Bytes.insert(Bytes.end(), {0x41, 0xd1, 0xe8, 0xeb, 0xe3, 0x83, 0xf1, 1,
                               0x41, 0xd1, 0xe8, 0xeb, 0xdb});
    if (ReadByte)
      Bytes.insert(Bytes.end(), {0x41, 0x0f, 0xb6, 0xc3}); // movzx eax,r11b
    else
      Bytes.insert(Bytes.end(), {0x4c, 0x89, 0xd8});     // mov rax,r11
    Bytes.insert(Bytes.end(), {0x48, 0xd3, 0xe0, 0xc3}); // shl rax,cl; ret
    return Bytes;
  };
  runIntegerReturnSources(Arch::X64, Code(3, false), R"(
int main(void) {
    return choose_result(0,1)!=0x101 || choose_result(1,1)!=0x608 ||
           choose_result(0,3)!=0x103 || choose_result(1,3)!=0x60c ||
           choose_result(0,5)!=0x206 || choose_result(1,5)!=0x306 ||
           choose_result(0,6)!=0x206 || choose_result(1,6)!=0x306;
}
)");
  const char *Collision = R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "both entry arms can produce the same shifted value");
int main(void) { choose_result(0,5); choose_result(1,6); return 0; }
)";
  runIntegerReturnSources(Arch::X64, Code(2, false), Collision);
  runIntegerReturnSources(Arch::X64, Code(3, true), Collision);
  // Reading CL on the byte-writing latch makes the two orders distinguishable.
  runIntegerReturnSources(Arch::X64, Code(3, false, true), R"(
int main(void) {
    return choose_result(0,5)!=0x202 || choose_result(0,6)!=0x200 ||
           choose_result(1,5)!=0x303 || choose_result(1,6)!=0x302;
}
)");
  runIntegerReturnSources(Arch::X64, Code(3, true, true), Collision);
}

TEST(ReturnContract, I386TwoLatchesCanProveTheShiftOfJustDL) {
  // EAX holds the schedule until the exit. An odd bit updates DL, an even
  // bit updates ECX, and MOVZX observes only DL before the variable shift.
  std::vector<uint8_t> Bytes = {
      0x81, 0x7c, 0x24, 8,    1,    1,    0,    0,    0x74, 0x23, 0x8b, 0x44,
      0x24, 8,    0x83, 0x7c, 0x24, 4,    0,    0x74, 0x0c, 0xba, 4,    2,
      0,    0,    0xb9, 1,    0,    0,    0,    0xeb, 0x0d, 0xba, 1,    1,
      0,    0,    0xb9, 0,    0,    0,    0,    0xeb, 1,    0xc3, 0x85, 0xc0,
      0x74, 0x1a, 0x83, 0xf8, 1,    0x74, 0x15, 0xa9, 1,    0,    0,    0,
      0x74, 7,    0x80, 0xf2, 2,    0xd1, 0xe8, 0xeb, 0xe9, 0x83, 0xf1, 4,
      0xd1, 0xe8, 0xeb, 0xe2, 0x0f, 0xb6, 0xc2, 0xd3, 0xe0, 0xc3};
  const char *Expected = R"(
int main(void) {
    return choose_result(0,1)!=1 || choose_result(1,1)!=8 ||
           choose_result(0,3)!=3 || choose_result(1,3)!=12 ||
           choose_result(0,5)!=48 || choose_result(1,5)!=192 ||
           choose_result(0,6)!=48 || choose_result(1,6)!=192;
}
)";
  runIntegerReturnSources(Arch::X86, Bytes, Expected);
  // Write just DL on both entries. The upper bits of EDX are unavailable.
  for (auto I : {21u, 33u}) {
    ASSERT_EQ(Bytes[I], 0xba); // mov edx,imm32
    Bytes[I] = 0xb2;           // mov dl,imm8
    std::fill_n(Bytes.begin() + I + 2, 3, 0x90);
  }
  runIntegerReturnSources(Arch::X86, Bytes, Expected);
}

static void checkX86WordLatch(Arch Target, bool MixedSeeds) {
  SCOPED_TRACE(static_cast<int>(Target));
  const auto Code = [&](uint8_t Low, uint8_t High, uint8_t ByteOperand,
                        bool LeftWord = false, bool RightWord = false) {
    // Return bare for mode 257. Otherwise EAX holds the schedule and the
    // first argument selects the initial EDX and shift count.
    std::vector<uint8_t> Bytes;
    if (Target == Arch::X86)
      Bytes = {0x81, 0x7c, 0x24, 8,    1, 1,    0,    0,    0x75, 1,
               0xc3, 0x8b, 0x44, 0x24, 8, 0x83, 0x7c, 0x24, 4,    0};
    else
      Bytes = {0x81, 0xfe, 1, 1, 0, 0, 0x75, 1, 0xc3, 0x89, 0xf0, 0x85, 0xff};
    const auto Seed = [&](bool Word, uint8_t Lo, uint8_t Hi) {
      if (Word) // Pad MOV DX,imm16 with a NOP to preserve branch distances.
        Bytes.insert(Bytes.end(), {0x66, 0xba, Lo, Hi, 0x90});
      else
        Bytes.insert(Bytes.end(), {0xba, Lo, Hi, 0, 0});
    };
    Bytes.insert(Bytes.end(), {0x74, 12});
    Seed(RightWord, 4, 4);
    Bytes.insert(Bytes.end(), {0xb9, 1, 0, 0, 0, 0xeb, 10});
    Seed(LeftWord, Low, High);
    Bytes.insert(
        Bytes.end(),
        {0xb9, 0, 0, 0, 0,
         // On odd trips XOR DX with 0x202, on even trips XOR ECX with one.
         0x85, 0xc0, 0x74, 28, 0x83, 0xf8, 1, 0x74, 23, 0xa9, 1, 0, 0, 0, 0x74,
         9, 0x66, 0x81, 0xf2, 2, 2, 0xd1, 0xe8, 0xeb, 0xe7, 0x83, 0xf1, 1, 0xd1,
         0xe8, 0xeb, 0xe0,
         // MOVZX from DL or DH, then SHL EAX,CL and RET.
         0x0f, 0xb6, ByteOperand, 0xd3, 0xe0, 0xc3});
    return Bytes;
  };
  const char *Distinct = R"(
int main(void) {
    return choose_result(0,0)!=130 || choose_result(1,0)!=8 ||
           choose_result(0,3)!=128 || choose_result(1,3)!=12 ||
           choose_result(0,5)!=256 || choose_result(1,6)!=6;
}
)";
  const char *Overlap = R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "both entry arms can shift the selected byte to six");
int main(void) { choose_result(0,5); choose_result(1,6); return 0; }
)";
  constexpr uint8_t DL = 0xc2, DH = 0xc6;
  if (!MixedSeeds) {
    runIntegerReturnSources(Target, Code(0x82, 1, DL), Distinct);
    runIntegerReturnSources(Target, Code(0x82, 1, DH), Overlap);
    runIntegerReturnSources(Target, Code(1, 0x82, DL), Overlap);
    runIntegerReturnSources(Target, Code(1, 0x82, DH), Distinct);
    return;
  }
  for (bool LeftWord : {false, true}) {
    runIntegerReturnSources(Target, Code(0x82, 1, DL, LeftWord, !LeftWord),
                            Distinct);
    runIntegerReturnSources(Target, Code(0x82, 1, DH, LeftWord, !LeftWord),
                            Overlap);
  }
  if (Target == Arch::X86) {
    // MOV EAX,EDX takes the unknown upper bytes on the left. The whole
    // EDX definition on the right cannot supply those bytes.
    auto Whole = Code(0x82, 1, DL, true, false);
    Whole.resize(Whole.size() - 6);
    Whole.insert(Whole.end(), {0x89, 0xd0, 0xd3, 0xe0, 0xc3});
    runIntegerReturnSources(Target, std::move(Whole), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "the partial seed leaves the upper word unavailable");
int main(void) { choose_result(1,3); choose_result(0,257); return 0; }
)");
  }
}

TEST(ReturnContract, X86WordLatchFeedsTheSelectedExitByte) {
  for (Arch Target : {Arch::X86, Arch::X64})
    checkX86WordLatch(Target, false);
}

TEST(ReturnContract, I386MixedWordSeedsKeepTheObservedBytes) {
  checkX86WordLatch(Arch::X86, true);
}

TEST(ReturnContract, X64MixedWordSeedsKeepTheObservedBytes) {
  checkX86WordLatch(Arch::X64, true);
}

TEST(ReturnContract, I386SharedShiftUsesOnlyTheSelectedCarrier) {
  const auto WithUpdate = [](uint8_t Update) {
    return std::vector<uint8_t>{
        // Bare return for mode 257. Otherwise bit six of ECX selects EDX or
        // EAX.
        0x81, 0x7c, 0x24, 8, 1, 1, 0, 0, 0x74, 31, 0x83, 0x7c, 0x24, 4, 0, 0x74,
        12, 0xba, 4, 0, 0, 0, 0xb9, 0x41, 2, 0, 0, 0xeb, 13, 0xb8, 1, 0, 0, 0,
        0xb9, 0, 2, 0, 0, 0xeb, 1, 0xc3,
        // Mode and the two-trip counter in ECX decide whether to take the
        // latch.
        0xf7, 0x44, 0x24, 8, 1, 0, 0, 0, 0x74, 53, 0xf7, 0xc1, 0, 2, 0, 0, 0x75,
        18, 0xf7, 0xc1, 0, 1, 0, 0, 0x74, 37, 0xf7, 0x44, 0x24, 8, 2, 0, 0, 0,
        0x74, 27,
        // XOR only the selected carrier. Decrement the trip count, then update
        // CL.
        0xf7, 0xc1, 0x40, 0, 0, 0, 0x75, 5, 0x83, 0xf0, 2, 0xeb, 3, 0x83, 0xf2,
        2, 0x81, 0xe9, 0, 1, 0, 0, 0x83, 0xf1, Update, 0xeb, 0xc1,
        // Conditionally copy EDX into EAX, then shift EAX by CL.
        0xf7, 0xc1, 0x40, 0, 0, 0, 0x74, 4, 0x89, 0xd0, 0xeb, 0, 0xd3, 0xe0,
        0x25, 0xff, 1, 0, 0, 0xc3};
  };
  runIntegerReturnSources(Arch::X86, WithUpdate(2), R"(
int main(void) {
    return choose_result(0,0)!=1 || choose_result(1,0)!=8 ||
           choose_result(0,1)!=12 || choose_result(1,1)!=48 ||
           choose_result(0,3)!=1 || choose_result(1,3)!=8;
}
)");
  runIntegerReturnSources(Arch::X86, WithUpdate(1), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "both carriers can yield six on the first latch");
int main(void) { choose_result(0,1); choose_result(1,257); return 0; }
)");
}

TEST(ReturnContract, AArch64SharedShiftTestsTheCarrierWithItsWordView) {
  for (bool Collision : {false, true}) {
    const uint32_t Words[] = {
        // Bare exit uses incoming X0. The arms set X9 or X0 and the selector
        // X3.
        0xf104043f, 0x54000100, 0xb4000080, 0xd2800089, 0xd2804823, 0x14000005,
        0xd2800020, 0xd2804003, 0x14000002, 0xd65f03c0,
        // TBZ/TBNZ read W1 and W3 to choose a trip count and a carrier.
        0x36000161, 0x37480063, 0x36400123, 0x36080101, 0x37300063,
        // EOR the active register with two, subtract 256 from X3, update its
        // count.
        0xd27f0000, 0x14000002, 0xd27f0129, 0xd1040063,
        Collision ? 0xd2400063u : 0xd27f0063u, 0x17fffff6,
        // tbz w3,6,shift; mov x0,x9; b shift; lslv x0,x0,x3; and w0,w0,511; ret
        0x36300063, 0xaa0903e0, 0x14000001, 0x9ac32000, 0x12002000, 0xd65f03c0};
    std::vector<uint8_t> Code;
    for (uint32_t Word : Words)
      for (unsigned Shift = 0; Shift < 32; Shift += 8)
        Code.push_back(static_cast<uint8_t>(Word >> Shift));
    runIntegerReturnSources(Arch::AArch64, std::move(Code), R"(
int main(void) {
    if (choose_result(0,0)!=1 || choose_result(1,0)!=8) return 1;
    if (choose_result(0,1)!=(COLLISION ? 6 : 12) ||
        choose_result(1,1)!=(COLLISION ? 6 : 48)) return 2;
    if (choose_result(0,3)!=1 || choose_result(1,3)!=8) return 3;
    uint64_t incoming = UINT64_C(0x1234567887654321);
    return (uint64_t)choose_result(incoming,257)!=incoming;
}
)",
                            Collision ? "#define COLLISION 1\n"
                                      : "#define COLLISION 0\n");
  }
}

TEST(ReturnContract, MIPSDelaySlotForwardsTheOtherArmsShiftOperand) {
  for (Arch Target : {Arch::MIPS64, Arch::MIPS64EL}) {
    const auto WithMask = [&](uint32_t Mask) {
      const uint32_t Words[] = {
          // Select (t2,t1)=(129,1) or (v0,t1)=(2,0). Mode 257 returns bare.
          0x640c0101, 0x10ac000b, 0, 0x10800005, 0, 0x640e0081, 0x640d0001,
          0x10000007, 0, 0x64020002, 0x640d0000, 0x10000005, 0, 0x03e00008, 0,
          // A separate branch copies t2 to v0 in its slot. Both arms shift
          // v0 by t1 and mask it in the return slot.
          0x10000001, 0x01c01025, 0x01a21014, 0x03e00008, 0x30420000 | Mask};
      std::vector<uint8_t> Code;
      for (uint32_t Word : Words)
        for (unsigned I = 0; I < 4; ++I)
          Code.push_back(Word >> (8 * (Target == Arch::MIPS64EL ? I : 3 - I)));
      return Code;
    };
    SCOPED_TRACE(static_cast<unsigned>(Target));
    runIntegerReturnSources(Target, WithMask(511), R"(
int main(void) { return choose_result(0,0)!=2 || choose_result(1,0)!=258; }
)");
    runIntegerReturnSources(Target, WithMask(255), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "the observed byte is two on both arms");
int main(void) { choose_result(1,0); choose_result(0,257); return 0; }
)");
  }
}

TEST(ReturnContract, SharedAArch64WordShiftKeepsEachLatchAndTheIncomingX0) {
  for (const bool Collision : {false, true}) {
    SCOPED_TRACE(Collision);
    const uint32_t Words[] = {
        // cmp x1,257; b.eq bare; and x4,x1,3; cbz x0,left
        0xf104043f, 0x54000120, 0x92400424, 0xb4000080,
        // (w0,w3) = (4,1) or (1,0); branch to head; bare: ret
        0x52800080, 0x52800023, 0x14000005, 0x52800020, 0x52800003, 0x14000002,
        0xd65f03c0,
        // head: cbz x4,done; tbnz x1,2,other; eor w0,w0,2; eor w3,w3,mask
        0xb4000124, 0x371000a1, 0x521f0000,
        Collision ? 0x52000063u : 0x521f0063u,
        // sub x4,x4,1; b head; other: eor w3,w3,32; sub x4,x4,1; b head
        0xd1000484, 0x17fffffb, 0x521b0063, 0xd1000484, 0x17fffff8,
        // done: lslv w0,w0,w3; ret
        0x1ac32000, 0xd65f03c0};
    std::vector<uint8_t> Code;
    for (uint32_t Word : Words)
      for (unsigned Shift = 0; Shift < 32; Shift += 8)
        Code.push_back(static_cast<uint8_t>(Word >> Shift));
    runIntegerReturnSources(Arch::AArch64, std::move(Code), R"(
int main(void) {
    for (unsigned n=0;n!=8;++n) {
        int changed = !(n & 4) && (n & 1);
        if (choose_result(0,n)!=(changed ? (COLLISION ? 6 : 12) : 1) ||
            choose_result(1,n)!=(changed ? (COLLISION ? 6 : 48) : 8)) return 1;
    }
    uint64_t incoming = UINT64_C(0x1234567887654321);
    return (uint64_t)choose_result(incoming,257)!=incoming;
}
)",
                            Collision ? "#define COLLISION 1\n"
                                      : "#define COLLISION 0\n");
  }
}

static std::vector<uint8_t> instructionBytes(llvm::ArrayRef<uint32_t> Words,
                                             bool Little) {
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned I = 0; I < 4; ++I)
      Code.push_back(static_cast<uint8_t>(Word >> (8 * (Little ? I : 3 - I))));
  return Code;
}

TEST(ReturnContract, MaskedStatusGuardsTheReturnedSelection) {
  // cbz w0,skip; ands w8,w1,#1; csel w9,w3,w9,ne; b check;
  // skip: mov w8,#4; check: tst w8,#~4; b.ne done; mov w9,w2;
  // done: mov w0,w9; ret
  // W9 need not be initialized on either arm that falls through to MOV.
  const uint32_t Words[] = {0x34000080, 0x72000028, 0x1a891069, 0x14000002,
                            0x52800088, 0x721d791f, 0x54000041, 0x2a0203e9,
                            0x2a0903e0, 0xd65f03c0};
  for (bool NoOpt : {false, true})
    runIntegerReturnSources(Arch::AArch64, instructionBytes(Words, true), R"(
int main(void) {
    for (unsigned gate = 0; gate < 2; ++gate)
        for (unsigned flags = 0; flags < 8; ++flags) {
            unsigned expected = gate && (flags & 1) ? 29 : 17;
            if (choose_result(gate, flags, 17, 29) != expected) return 1;
        }
    return 0;
}
)",
                            "", NoOpt, /*RequireDefined=*/true);
}

TEST(ReturnContract, MaskedStatusCarriesTheCurrentIterationToTheExit) {
  for (bool Or : {false, true}) {
    SCOPED_TRACE(Or);
    // cbz w0,none; mov w10,#0; loop: lsr w11,w1,w10; cbz w11,skip;
    // ands w8,w11,#1; csel w9,w10,w9,ne; b join; skip: mov w8,#4;
    // join: cbz w1,test; add w12,w10,#1
    std::vector<uint32_t> Words = {Or ? 0x34000200u : 0x340001e0u,
                                   0x5280000a,
                                   0x1aca242b,
                                   0x3400008b,
                                   0x72000168,
                                   0x1a891149,
                                   0x14000002,
                                   0x52800088,
                                   0x34000041,
                                   0x1100054c};
    // test: orr w8,w8,#4; cmp w8,#4  or  tst w8,#~4
    if (Or)
      Words.insert(Words.end(), {0x321e0108, 0x7100111f});
    else
      Words.push_back(0x721d791f);
    // b.ne done; add w10,w10,#1; cmp w10,w0; b.ne loop;
    // none: mov w9,w2; done: mov w0,w9; ret
    Words.insert(Words.end(), {0x540000a1, 0x1100054a, 0x6b00015f,
                               Or ? 0x54fffe61u : 0x54fffe81u, 0x2a0203e9,
                               0x2a0903e0, 0xd65f03c0});
    for (bool NoOpt : {false, true})
      runIntegerReturnSources(Arch::AArch64, instructionBytes(Words, true), R"(
int main(void) {
    for (unsigned n = 0; n <= 4; ++n)
        for (unsigned flags = 0; flags < 16; ++flags) {
            unsigned expected = 0xdac73215u;
            for (unsigned i = 0; i < n; ++i)
                if ((flags >> i) & 1) { expected = i; break; }
            if ((unsigned)choose_result(n, flags, 0xdac73215u) != expected)
                return 1;
        }
    return 0;
}
)",
                              "", NoOpt, /*RequireDefined=*/true);
  }
}

TEST(ReturnContract, LeftShiftReadsOnlyLanesReachingTheConsumer) {
  const auto Input = rax(1), Output = temporary(8);
  const auto Read = [&](MedVar Count, MedByteMask Bytes) {
    MedByteDemand Demand(getTargetRegInfo(Arch::X64), false);
    auto Shift = operation(NdOp::INT_LEFT, Output, {Input, Count});
    Demand.define(Shift);
    Demand.need(Output, Bytes);
    Demand.settle();
    return Demand.bytesRead(Input);
  };
  // Two byte-wide port reads, merged as (first << 8) + second,
  // are observed only through the low word.
  EXPECT_EQ(Read(MedVar::makeConst(8, 8), 3), 1u);
  EXPECT_EQ(Read(MedVar::makeConst(8, 8), 1), 0u);
  EXPECT_EQ(Read(MedVar::makeConst(7, 8), 2), 3u);
  EXPECT_EQ(Read(MedVar::makeConst(12, 8), 4), 3u);
  EXPECT_EQ(Read(MedVar::makeConst(63, 8), 0x80), 1u);
  EXPECT_EQ(Read(MedVar::makeConst(64, 8), 2), 3u);
  EXPECT_EQ(Read(temporary(9), 4), 7u);
  EXPECT_EQ(
      Read(MedVar::makeConst(8, 8, ConstantAddressProvenance::AddressFragment),
           4),
      7u);
}

TEST(ReturnContract, ReturnByteMergeUsesOnlyAnEstablishedNarrowResult) {
  for (bool Narrow : {false, true}) {
    auto F = function(CallerEntry, {block({returning(rax(1))})});
    F.DefinedReturnBytes = 1;
    if (Narrow)
      F.ReturnType = NdType::makeInt(1);
    MedByteDemand Demand(getTargetRegInfo(Arch::X64), false);
    Demand.settle(F, 1);
    EXPECT_EQ(Demand.bytesRead(rax(1)), Narrow ? 1u : 0xffu);
  }
}

// A function's entry copies each register it reads onto itself. That says
// nothing of the register's bytes: a mask takes them all.
TEST(ReturnContract, ARegisterAsEnteredHasNoZeroBytes) {
  const MedVar Entered = inRegister(x86reg::RSI, 4, 2, 0), Kept = rax(1),
               Output = temporary(8);
  const auto Seed = operation(NdOp::COPY, Entered, {Entered}),
             Masked = operation(NdOp::INT_AND, Output, {Kept, Entered});
  MedByteDemand Demand(getTargetRegInfo(Arch::X64), false);
  Demand.define(Seed);
  Demand.define(Masked);
  Demand.need(Output, 0xf);
  Demand.settle();
  EXPECT_EQ(Demand.zeroBytes(Entered), 0u);
  EXPECT_EQ(Demand.bytesRead(Kept), 0xfu);
}

TEST(ReturnContract, UnalignedByteExtractionReadsBothSourceBytes) {
  const auto Input = rax(1), Output = temporary(8);
  const auto Read = [&](MedVar Count) {
    MedByteDemand Demand(getTargetRegInfo(Arch::X64), false);
    auto Shift = operation(NdOp::INT_RIGHT, Output, {Input, Count});
    Demand.define(Shift);
    Demand.need(Output, 1);
    Demand.settle();
    return Demand.bytesRead(Input);
  };
  EXPECT_EQ(Read(MedVar::makeConst(8, 8)), 0b10u);
  EXPECT_EQ(Read(MedVar::makeConst(12, 8)), 0b110u);
  EXPECT_EQ(Read(MedVar::makeConst(63, 8)), 0b10000000u);
  EXPECT_EQ(
      Read(MedVar::makeConst(8, 8, ConstantAddressProvenance::AddressFragment)),
      0xffu);
  EXPECT_EQ(Read(temporary(9)), 0xffu);
}

TEST(ReturnContract, ZeroByteSliceRetainsItsBoundAcrossSharedMasks) {
  constexpr int Limit = limits::ir::kMedByteDemandZeroByteValues;
  std::vector<MedOp> Copies;
  for (int I = 0; I <= Limit; ++I)
    Copies.push_back(
        operation(NdOp::COPY, temporary(I),
                  {I ? temporary(I - 1) : MedVar::makeConst(255, 8)}));
  const auto Input = rax(1);
  const auto Masked = operation(NdOp::INT_AND, temporary(Limit + 1),
                                {Input, Copies.back().Output});
  const auto PrefixMask =
      operation(NdOp::INT_AND, temporary(Limit + 2),
                {Copies.front().Output, MedVar::makeConst(255, 8)});
  const auto Read = [&](bool UsePrefix) {
    MedByteDemand Demand(getTargetRegInfo(Arch::X64), false);
    for (const MedOp &Op : Copies)
      Demand.define(Op);
    Demand.define(Masked);
    Demand.define(PrefixMask);
    Demand.need(Masked.Output, 0xff);
    if (UsePrefix)
      Demand.need(PrefixMask.Output, 0xff);
    Demand.settle();
    return Demand.bytesRead(Input);
  };
  // The full chain is one value past the bound. With its first value already
  // proved zero in the upper bytes, the rest fits in one query.
  EXPECT_EQ(Read(false), 0xffu);
  EXPECT_EQ(Read(true), 1u);
}

TEST(ReturnContract, AArch64PartialSeedNeedsOnlyTheObservedBytes) {
  const uint32_t Words[] = {
      // MOVZ X9 on the right, MOVK X9 on the left. Schedule 257 returns X0.
      0xf104043f, 0x54000120, 0xaa0103e4, 0xb4000080, 0xd2808089, 0xd2800023,
      0x14000005, 0xf2803049, 0xd2800003, 0x14000002, 0xd65f03c0,
      // Odd trips toggle bits 1 and 9 through BFI, even trips toggle X3.
      0xb4000184, 0xf100049f, 0x54000140, 0x360000c4, 0x5217012c, 0x521f018c,
      0xb3403d89, 0xd341fc84, 0x17fffff8, 0xd2400063, 0xd341fc84, 0x17fffff5,
      // UXTB W0,W9; LSLV X0,X0,X3; RET.
      0x53001d20, 0x9ac32000, 0xd65f03c0};
  for (bool NoOpt : {false, true})
    runIntegerReturnSources(Arch::AArch64, instructionBytes(Words, true), R"(
int main(void) {
    return choose_result(0,0)!=130 || choose_result(1,0)!=8 ||
           choose_result(0,3)!=128 || choose_result(1,3)!=12 ||
           choose_result(0,5)!=256 || choose_result(1,6)!=6 ||
           choose_result(53,257)!=53;
}
)",
                            "", NoOpt);
  // Supply the preserved bytes from X2, then observe the entire X9.
  std::vector<uint32_t> Whole(std::begin(Words), std::end(Words));
  Whole[Whole.size() - 3] = 0xaa0903e0;    // MOV X0,X9
  Whole.insert(Whole.begin(), 0xaa0203e9); // MOV X9,X2
  runIntegerReturnSources(Arch::AArch64, instructionBytes(Whole, true), R"(
int main(void) {
    uint64_t upper = UINT64_C(0x123456789abc0000);
    return (uint64_t)choose_result(0,0,upper)!=(upper|386) ||
           (uint64_t)choose_result(0,3,upper)!=(upper|896) ||
           choose_result(1,0,upper)!=2056;
}
)");
}

TEST(ReturnContract, MIPSPartialSeedReadsOnlyTheSelectedByteOfA6) {
  for (Arch Target :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    uint32_t Words[] = {
        // The left seed preserves A6 above bit 15. The right writes it whole.
        0x640c0101, 0x10ac000a, 0, 0x10800004, 0x00a07025, 0x640a0404,
        0x10000007, 0x640d0001, 0x340c0182, 0x7d8a7807, 0x10000003, 0x640d0000,
        0x03e00008, 0, 0x11c0000c, 0x640c0001, 0x11cc000a, 0x31cc0001,
        0x11800005, 0, 0x394c0202, 0x000e707a, 0x1000fff7, 0x7d8a7807,
        0x000e707a, 0x1000fff4, 0x39ad0001,
        // ANDI V0,A6,255; JR RA; DSLLV V0,V0,T1.
        0x314200ff, 0x03e00008, 0x01a21014};
    runIntegerReturnSources(
        Target, instructionBytes(Words, archLittleEndian(Target)), R"(
int main(void) {
    return choose_result(0,0)!=130 || choose_result(1,0)!=8 ||
           choose_result(0,3)!=128 || choose_result(1,3)!=12 ||
           choose_result(0,5)!=256 || choose_result(1,6)!=6;
}
)");
    Words[std::size(Words) - 3] = 0x7d423a03; // DEXT V0,A6,8,8
    runIntegerReturnSources(
        Target, instructionBytes(Words, archLittleEndian(Target)), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "both entries can shift the high byte to six");
int main(void) { choose_result(0,5); choose_result(1,6); return 0; }
)");
  }
}

TEST(ReturnContract, MIPSTwoLatchesCarryTheValueSetBeforeTheCountChoice) {
  for (Arch Target :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    const auto Code = [&](uint32_t CountMask) {
      const uint32_t Words[] = {
          // The bare path returns with V0 untouched. Otherwise set A6 to
          // 0x101 before choosing an initial count of zero or one in T1.
          0x640c0101, 0x10ac0008, 0, 0x640a0101, 0x10800003, 0x00a07025,
          0x10000005, 0x640d0001, 0x10000003, 0x640d0000, 0x03e00008, 0,
          // Stop at schedule zero or one. An odd trip replaces the low byte
          // of A6 with DINS in the branch slot. An even trip changes T1 there.
          0x11c0000c, 0x640c0001, 0x11cc000a, 0x31cc0001, 0x11800005, 0,
          0x394c0002, 0x000e707a, 0x1000fff7, 0x7d8a3807, 0x000e707a,
          0x1000fff4, 0x39ad0000u | CountMask,
          // Move A6 to V0 and shift by T1 in the return delay slot.
          0x01401025, 0x03e00008, 0x01a21014};
      return instructionBytes(Words, archLittleEndian(Target));
    };
    runIntegerReturnSources(Target, Code(4), R"(
int main(void) {
    return choose_result(0,1)!=257 || choose_result(1,1)!=514 ||
           choose_result(0,3)!=259 || choose_result(1,3)!=518 ||
           choose_result(0,5)!=(259u<<4) || choose_result(1,6)!=(259u<<5);
}
)");
    runIntegerReturnSources(Target, Code(1), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "both entries can reach the same count with the same value");
int main(void) { choose_result(0,5); choose_result(1,6); return 0; }
)");
  }
}

TEST(ReturnContract, SharedMIPSShiftCountChangesInTheBackedgeSlot) {
  for (const bool Little : {false, true}) {
    SCOPED_TRACE(Little);
    const auto WithCountUpdate = [&](uint16_t Mask) {
      const uint32_t Words[] = {
          // daddiu t0,zero,257; beq a1,t0,bare; nop; andi t2,a1,3
          0x640c0101, 0x10ac000c, 0, 0x30ae0003,
          // beqz a0,left; nop; v0=4; t1=1; b head; nop
          0x10800005, 0, 0x64020004, 0x640d0001, 0x10000007, 0,
          // left: v0=1; t1=0; b head; nop; bare: jr ra; nop
          0x64020001, 0x640d0000, 0x10000003, 0, 0x03e00008, 0,
          // head: beqz t2,done; nop; xori v0,v0,2; daddiu t2,t2,-1
          0x11c00005, 0, 0x38420002, 0x65ceffff,
          // b head; xori t1,t1,Mask; done: jr ra; dsllv v0,v0,t1
          0x1000fffb, 0x39ad0000u | Mask, 0x03e00008, 0x01a21014};
      return instructionBytes(Words, Little);
    };
    const Arch Target = Little ? Arch::MIPS64EL : Arch::MIPS64;
    runIntegerReturnSources(Target, WithCountUpdate(2), R"(
int main(void) {
    for (unsigned n=0;n!=4;++n) {
        if (choose_result(0,n)!=(n%2?12:1) ||
            choose_result(1,n)!=(n%2?48:8)) return 1;
    }
    return 0;
}
)");
    runIntegerReturnSources(Target, WithCountUpdate(1), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0,0)),void),
               "both entry paths can return six after one trip");
int main(void) { choose_result(0,1); choose_result(1,3); return 0; }
)");
  }
}

TEST(ReturnContract, SharedMIPSRegisterShiftObservesTheDelaySlotMask) {
  std::vector<uint8_t> Code = {
      1,    1,    12,   0x64, 11, 0, 0xac, 0x10,
      0,    0,    0,    0,                       // mode 257 goes to bare
      0x25, 0x68, 0xa0, 0,    2,  0, 0xad, 0x31, // count = a1 & 2
      4,    0,    0x80, 0x10, 0,  0, 0,    0,    // beqz a0,left; nop
      5,    0,    2,    0x64, 6,  0, 0,    0x10,
      0,    0,    0,    0, // v0=5; b shared
      0,    0,    2,    0x64, 3,  0, 0,    0x10,
      0,    0,    0,    0,                    // left: v0=0; b shared
      8,    0,    0xe0, 3,    0,  0, 0,    0, // bare: jr ra; nop
      0x16, 0x10, 0xa2, 1,    8,  0, 0xe0, 3,
      1,    0,    0x42, 0x30}; // dsrlv; jr ra; andi v0,1
  runIntegerReturnSources(Arch::MIPS64EL, Code, R"(
int main(void) {
    return choose_result(0, 2) != 0 || choose_result(1, 0) != 1 ||
           choose_result(1, 66) != 1;
}
)");
  Code[28] = 1; // A count of two erases the only distinguishing bit.
  runIntegerReturnSources(Arch::MIPS64EL, std::move(Code), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0, 0)), void),
               "one surviving count is insufficient");
int main(void) { choose_result(1, 2); choose_result(0, 257); return 0; }
)");
}

TEST(ReturnContract, SharedMIPSWordShiftChecksTheOperandOnEachArm) {
  std::vector<uint8_t> Code = {
      1, 1, 12,   0x64, 11, 0,    0xac, 0x10,
      0, 0, 0,    0,                          // mode 257 goes to bare
      5, 0, 0x80, 0x10, 0,  0,    0,    0,    // beqz a0,left; nop
      2, 0, 2,    0x64, 0,  0,    13,   0x64, // (v0,t1)=(2,0)
      7, 0, 0,    0x10, 0,  0,    0,    0,    // b shared; nop
      1, 0, 2,    0x64, 1,  0,    13,   0x64, // left: (v0,t1)=(1,1)
      3, 0, 0,    0x10, 0,  0,    0,    0,    // b shared; nop
      8, 0, 0xe0, 3,    0,  0,    0,    0,    // bare: jr ra; nop
      8, 0, 0xe0, 3,    6,  0x10, 0xa2, 1};   // shared: jr ra; srlv
  runIntegerReturnSources(Arch::MIPS64EL, Code, R"(
int main(void) {
    return choose_result(0, 0) != 0 || choose_result(1, 0) != 2;
}
)");
  std::swap(Code[24], Code[40]); // 1 >> 0 and 2 >> 1 coincide.
  runIntegerReturnSources(Arch::MIPS64EL, std::move(Code), R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0, 0)), void),
               "both guarded results are one");
int main(void) { choose_result(0, 0); choose_result(1, 257); return 0; }
)");
}

TEST(ReturnContract, SharedMIPSSignExtensionRequiresAWordOnEachArm) {
  std::vector<uint8_t> Code = {
      2,    0,    12,   0x64, 9,    0,    0xac, 0x10,
      0,    0,    0,    0,                         // mode 2 goes to bare
      4,    0,    0x80, 0x10, 0,    0,    0,    0, // beqz a0,left; nop
      0xf9, 3,    2,    0x64, 6,    0,    0,    0x10,
      0,    0,    0,    0, // v0 = 0x3f9; b shared
      1,    4,    2,    0x64, 3,    0,    0,    0x10,
      0,    0,    0,    0,                            // left: v0 = 0x401
      8,    0,    0xe0, 3,    0,    0,    0,    0,    // bare: jr ra; nop
      0xfa, 0x10, 2,    0,    0x20, 0x14, 2,    0x7c, // dsrl v0,3; seb v0,v0
      8,    0,    0xe0, 3,    0xfe, 0x17, 2,    0};   // jr ra; dsrl32 v0,31
  runIntegerReturnSources(Arch::MIPS64EL, Code, R"(
int main(void) {
    return choose_result(0, 0) != 1 || choose_result(1, 0) != 0;
}
)");
  // Shifting -8 by 3 or 32 still leaves a value outside SEB's word domain.
  Code[20] = 0xf8;
  Code[21] = 0xff;
  auto &ShiftEncoding = Code[Code.size() - 16];
  for (uint8_t Shift : {0xfa, 0x3e}) {
    SCOPED_TRACE(static_cast<unsigned>(Shift));
    ShiftEncoding = Shift;
    runIntegerReturnSources(
        Arch::MIPS64EL, Code, R"(
_Static_assert(__builtin_types_compatible_p(__typeof__(choose_result(0, 0)), void),
               "one valid result cannot prove a choice");
int main(void) {
    choose_result(0, 0);
    expect_word_trap = 1;
    choose_result(1, 0);
    return 2;
}
)",
        "#include <stdlib.h>\nstatic int expect_word_trap;\n"
        "#define __builtin_trap() _Exit(expect_word_trap ? 0 : 3)\n");
  }
  ShiftEncoding = 0x7e; // dsrl32 v0,v0,1 leaves at most 31 bits.
  runIntegerReturnSources(Arch::MIPS64EL, std::move(Code), R"(
int main(void) {
    return choose_result(0, 0) != 0 || choose_result(1, 0) != 1;
}
)");
}

TEST(ReturnContract, SharedMIPSReturnAppliesTheDelaySlotXor) {
  const std::vector<uint8_t> Arms = {
      2,    0,    12,   0x64, 9, 0, 0xac, 0x10,
      0,    0,    0,    0,                   // mode 2 branches to bare
      4,    0,    0x80, 0x10, 0, 0, 0,    0, // beqz a0,left
      0x15, 0x31, 2,    0x64, 6, 0, 0,    0x10,
      0,    0,    0,    0, // v0 = 0x3115; b shared
      0x14, 0x22, 2,    0x64, 3, 0, 0,    0x10,
      0,    0,    0,    0,                    // v0 = 0x2214; b shared
      8,    0,    0xe0, 3,    0, 0, 0,    0}; // bare: jr ra; nop
  auto Code = Arms;
  Code.insert(Code.end(), {8, 0, 0xe0, 3, 0xa5, 0, 0x42, 0x38}); // jr ra; xori
  runIntegerReturnSources(Arch::MIPS64EL, std::move(Code), R"(
int main(void) {
    return choose_result(0, 0) != 0x22b1 || choose_result(1, 0) != 0x31b0;
}
)");
  Code = Arms;
  Code.insert(Code.end(), {0xa5, 0, 0x42, 0x38, 8, 0, 0xe0, 3, 7, 0x7b, 2,
                           0x7c}); // xori; jr ra; dins v0,zero,12,4
  runIntegerReturnSources(Arch::MIPS64EL, std::move(Code), R"(
int main(void) {
    return choose_result(0, 0) != 0x2b1 || choose_result(1, 0) != 0x1b0;
}
)");
}

TEST(ReturnContract, SharedMIPSBranchLikelyExecutesOnlyTheTakenSlot) {
  for (bool BranchOnZero : {true, false}) {
    SCOPED_TRACE(BranchOnZero);
    const uint32_t Words[] = {
        0x640c0002,
        0x10ac000f,
        0, // mode 2 branches to the bare path
        0x640c0001,
        0x10ac0009,
        0, // mode 1 branches to the third constant
        0x10800004,
        0, // beqz a0,ten
        0x6402000f,
        0x10000009,
        0, // v0 = 15; b inner
        0x6402000a,
        0x10000006,
        0, // ten: v0 = 10; b inner
        0x6402001f,
        0x10000007,
        0, // v0 = 31; b done
        0x10000005,
        0,                                        // bare: b done
        BranchOnZero ? 0x50800003u : 0x54800003u, // inner: beqzl/bnezl a0,done
        0x64420007,                               // taken slot: daddiu v0,v0,7
        0x10000001,
        0,
        0x03e00008,
        0}; // b done; done: jr ra
    std::vector<uint8_t> Code;
    for (uint32_t Word : Words)
      for (unsigned Shift = 0; Shift < 32; Shift += 8)
        Code.push_back(static_cast<uint8_t>(Word >> Shift));
    runIntegerReturnSources(Arch::MIPS64EL, std::move(Code), R"(
int main(void) {
    return choose_result(0, 0) != (ON_ZERO ? 17 : 10) ||
           choose_result(1, 0) != (ON_ZERO ? 15 : 22) ||
           choose_result(0, 1) != 31;
}
)",
                            BranchOnZero ? "#define ON_ZERO 1\n"
                                         : "#define ON_ZERO 0\n");
  }
}

TEST(ReturnContract, AWin32FilterHasNoSayInItsParentsSecondWord) {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  MedVar High = inRegister(TRI.IntReturnReg2, 4, 1, 1);
  High.TheArch = Arch::X86;
  const auto Low = MedVar::makeConst(29, 4);
  const auto Write = operation(NdOp::COPY, High, {MedVar::makeConst(17, 4)});
  MedFunc F =
      function(CalleeEntry, {block({Write, returning(Low)}),
                             block({returning(MedVar::makeConst(1, 4))})});
  const va_t Filter = F.Entry + 16;
  F.Blocks[0].Ops.back().Addr = F.Entry + 4;
  F.Blocks[1].Ops.back().Addr = Filter + 3;
  auto &Chain = F.ExceptionMetadata.emplace().Registration.emplace();
  Chain.Scopes.emplace_back().FilterVA = Filter;
  auto &Display = F.RegistrationStates.emplace().Display.emplace();
  auto &Code = Display.Stretches.emplace_back();
  Code.Range = {Filter, Filter + 4};
  EXPECT_FALSE(returnsRegisterPairI64(F, TRI));
  Code.Owner = Filter;
  EXPECT_TRUE(returnsRegisterPairI64(F, TRI));
  // A handler that shares the parent's exit still owes its second word.
  Code.Owner = Filter + 8;
  EXPECT_FALSE(returnsRegisterPairI64(F, TRI));
  Display.FinallyReturns.insert(Filter + 3);
  EXPECT_TRUE(returnsRegisterPairI64(F, TRI));
  // A callback writing EDX cannot establish the parent's result on its own.
  Display.FinallyReturns.insert(F.Entry + 4);
  EXPECT_FALSE(returnsRegisterPairI64(F, TRI));
}

TEST(ReturnContract, BothWordsReachTheWin32RegistrationEpilogue) {
  const auto &TRI = getTargetRegInfo(Arch::X86);
  MedVar Low = inRegister(TRI.IntReturnReg, 4, 1, 1);
  MedVar High = inRegister(TRI.IntReturnReg2, 4, 2, 1);
  High.TheArch = Low.TheArch = Arch::X86;
  const auto First = MedVar::makeConst(0x89abcdef, 4);
  const auto Second = MedVar::makeConst(0x12345678, 4);
  for (bool Propagated : {false, true}) {
    SCOPED_TRACE(Propagated);
    auto Body = block({operation(NdOp::COPY, High, {Second})}, {}, {1});
    if (!Propagated)
      Body.Ops.push_back(operation(NdOp::COPY, Low, {First}));
    Body.StartAddr = CalleeEntry;
    auto Exit = block({returning(Propagated ? First : Low)}, {0});
    Exit.Ops.back().Addr = Exit.StartAddr = CalleeEntry + 16;
    MedFunc F = function(CalleeEntry, {Body, Exit});
    F.Name = "return_words";
    F.ExceptionMetadata.emplace().Registration.emplace();
    F.RegistrationStates.emplace().Display.emplace();
    ASSERT_TRUE(returnsRegisterPairI64(F, TRI));
    llvm::LLVMContext Context;
    MedLLVMEmitter Emitter;
    Emitter.setPreserveUnknownSourceValues(true);
    auto Module = Emitter.emit({F}, Context, "pair", Arch::X86, {}, nullptr,
                               BinaryFormat::COFF);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    CEmitterOptions Options;
    Options.TheArch = Arch::X86;
    Options.Format = BinaryFormat::COFF;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options));
    Out.flush();
    Source += R"(
int main(void) {
  return return_words() != UINT64_C(0x1234567889abcdef);
}
)";
    for (const char *Opt : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source, {Opt});
  }
}

TEST(ReturnContract, PropagatedFirstWordSurvivesAnIntegerPairReturn) {
  // Copy propagation turns mov rax,rdi; xor edx,edx; ret into RETURN RDI.
  // Do not fall back to the entry RAX, or substitute a partial register.
  for (bool Narrow : {false, true}) {
    SCOPED_TRACE(Narrow);
    MedVar Input = inRegister(x86reg::RDI, 8, 5, 0);
    const MedVar High = inRegister(x86reg::RDX, 8, 6, 1);
    MedFunc F =
        function(CalleeEntry,
                 {block({operation(NdOp::COPY, High, {MedVar::makeConst(0, 8)}),
                         returning(sized(Input, Narrow ? 4 : 8))})});
    F.Name = "make_words";
    F.MultiReturn = {{x86reg::RAX, 8, false}, {x86reg::RDX, 8, false}};
    F.Blocks.front().StartAddr = F.Entry;
    Input.Kind = MedVar::Param;
    F.Params.push_back(Input);
    F.TypedParams.push_back({"arg0", NdType::makeInt(8)});
    llvm::LLVMContext Context;
    MedLLVMEmitter Emitter;
    Emitter.setPreserveUnknownSourceValues(true);
    auto Module = Emitter.emit({F}, Context, "pair", Arch::X64, {}, nullptr,
                               BinaryFormat::ELF);
    ASSERT_TRUE(Module);
    ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options));
    Out.flush();
    if (Narrow) {
      EXPECT_TRUE(llvm::StringRef(Source).contains("__builtin_trap")) << Source;
      continue;
    }
    ASSERT_FALSE(llvm::StringRef(Source).contains("__builtin_trap")) << Source;
    Source += R"(
int main(void) {
  uint64_t value = UINT64_C(0x789ABCDE76543210);
  __auto_type pair = make_words(value);
  return pair.field_0 != value || pair.field_1 != 0;
}
)";
    for (const char *Opt : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source, {Opt});
  }
}

TEST(ReturnContract, ReadingTheLowLaneDoesNotReplaceTheReturnedWord) {
  // A byte store or a test of AX reads a view of the new value. It must
  // not select the previous block's RAX, or turn the read into a write.
  for (unsigned Width : {1u, 2u, 4u}) {
    SCOPED_TRACE(Width);
    const MedVar View = inRegister(x86reg::RAX, Width, 1, 1);
    auto F = function(
        CalleeEntry,
        {block({operation(NdOp::COPY, rax(1), {MedVar::makeConst(13, 8)})}, {},
               {1}),
         block({operation(NdOp::COPY, rax(2),
                          {MedVar::makeConst(0x123456789abcdef0, 8)}),
                operation(NdOp::SUBBYTES, View,
                          {rax(2), MedVar::makeConst(0, 4)}),
                returning(rax(2))},
               {0})});
    F.Name = "read_lane";
    F.Blocks.front().StartAddr = F.Entry;
    F.Blocks.back().StartAddr = F.Entry + 4;
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      if (LLVM) {
        llvm::LLVMContext Context;
        MedLLVMEmitter Emitter;
        Emitter.setPreserveUnknownSourceValues(true);
        auto Module = Emitter.emit({F}, Context, "lane", Arch::X64, {}, nullptr,
                                   Options.Format);
        ASSERT_TRUE(Module);
        ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options));
      } else {
        auto HighIR = MedToHighConverter().convert(F, Arch::X64);
        ASSERT_TRUE(HighCEmitter().emit({HighIR}, Out, Options));
      }
      Out.flush();
      ASSERT_FALSE(llvm::StringRef(Source).contains("__builtin_trap"))
          << Source;
      Source += "int main(void) { return read_lane() != "
                "UINT64_C(0x123456789abcdef0); }\n";
      for (const char *Opt : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(Source, {Opt});
    }
  }
}

TEST(ReturnContract, PairHighWordSurvivesALowRegisterView) {
  // A comparison can read DX after a full RDX definition. It does not
  // replace the other six bytes of an independently established pair.
  const MedVar High = inRegister(x86reg::RDX, 8, 1, 1);
  const MedVar View = inRegister(x86reg::RDX, 2, 2, 1);
  auto F = function(
      CalleeEntry,
      {block({operation(NdOp::COPY, rax(1), {MedVar::makeConst(29, 8)}),
              operation(NdOp::COPY, High,
                        {MedVar::makeConst(0x123456789abcdef0, 8)}),
              operation(NdOp::SUBBYTES, View, {High, MedVar::makeConst(0, 8)}),
              returning(rax(1))})});
  F.Name = "make_words";
  F.Blocks.front().StartAddr = F.Entry;
  F.MultiReturn = {{x86reg::RAX, 8, false}, {x86reg::RDX, 8, false}};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (LLVM) {
      llvm::LLVMContext Context;
      MedLLVMEmitter Emitter;
      Emitter.setPreserveUnknownSourceValues(true);
      auto Module = Emitter.emit({F}, Context, "pair", Arch::X64, {}, nullptr,
                                 Options.Format);
      ASSERT_TRUE(Module);
      ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
      ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options));
    } else {
      auto HighIR = MedToHighConverter().convert(F, Arch::X64);
      ASSERT_TRUE(HighCEmitter().emit({HighIR}, Out, Options));
    }
    Out.flush();
    ASSERT_FALSE(llvm::StringRef(Source).contains("__builtin_trap")) << Source;
    Source += "int main(void) { __auto_type p = make_words();\n";
    Source +=
        LLVM ? "uint64_t lo = p.field_0, hi = p.field_1;\n"
             : "uint64_t lo = (uint64_t)p, hi = (unsigned __int128)p >> 64;\n";
    Source += "return lo != 29 || hi != UINT64_C(0x123456789abcdef0); }\n";
    for (const char *Opt : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source, {Opt});
  }
}

TEST(ReturnContract, MissingPointerResultUsesTheSourceABIPointerWidth) {
  for (Arch Target : {Arch::MIPS64N32EL, Arch::MIPS64EL}) {
    const auto &TRI = getTargetRegInfo(Target);
    MedVar Link = inRegister(TRI.LinkRegister, TRI.FullRegWidth, 31, 0);
    Link.TheArch = Target;
    MedFunc F = function(CalleeEntry, {block({returning(Link)})});
    F.ReturnType = NdType::makePtr();
    F.Blocks.front().StartAddr = F.Entry;
    for (bool Source : {false, true}) {
      SCOPED_TRACE(testing::Message() << unsigned(Target) << " " << Source);
      llvm::LLVMContext Context;
      MedLLVMEmitter Emitter;
      Emitter.setPreserveUnknownSourceValues(Source);
      auto Module = Emitter.emit({F}, Context, "missing_pointer", Target, {},
                                 nullptr, BinaryFormat::ELF);
      ASSERT_TRUE(Module);
      ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
      const auto *Function = Module->getFunction(F.Name);
      ASSERT_TRUE(Function);
      const auto *Ret =
          llvm::dyn_cast<llvm::ReturnInst>(Function->back().getTerminator());
      ASSERT_TRUE(Ret);
      const auto *Pointer = Ret->getReturnValue();
      ASSERT_TRUE(Pointer && Pointer->getType()->isPointerTy());
      if (Source) {
        const auto *Cast = llvm::dyn_cast<llvm::IntToPtrInst>(Pointer);
        ASSERT_TRUE(Cast);
        EXPECT_TRUE(llvm_source_unknown::isValue(Cast->getOperand(0)));
        EXPECT_TRUE(Cast->getSrcTy()->isIntegerTy(TRI.PointerSize * 8));
      } else {
        EXPECT_TRUE(llvm::isa<llvm::ConstantPointerNull>(Pointer));
      }
    }
  }
}

TEST(ReturnContract, DeclaredReturnKeepsFullValueAfterNarrowRead) {
  for (bool Pointer : {false, true})
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(testing::Message() << Pointer << " " << NoOpt);
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Format = BinaryFormat::MachO;
      Image.Bits = Bitness::Bits64;
      Image.Base = Image.Entry = CalleeEntry;
      Segment Code;
      Code.VA = CalleeEntry;
      Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      // mov rax,rdi; mov [rsi],ax; ret. Reading AX leaves all of RAX intact.
      Code.Data = {0x48, 0x89, 0xf8, 0x66, 0x89, 0x06, 0xc3};
      Code.Size = Code.FileSz = Code.Data.size();
      auto FunctionSymbol = Symbol::makeFunc(CalleeEntry, Code.Size);
      FunctionSymbol.Name = "narrow_read_return";
      Image.Symbols.push_back(std::move(FunctionSymbol));
      Image.Segments.push_back(std::move(Code));
      SourceFunctionTypeHint Hint;
      Hint.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
      Hint.ReturnType = Pointer ? NdType::makePtr() : NdType::makeInt(8, false);
      Hint.Parameters = {{"value", Hint.ReturnType},
                         {"low", NdType::makePtr(NdType::makeInt(2, false))}};
      std::string Error;
      ASSERT_TRUE(assignDarwinScalarSourceABI(Hint, Arch::X64, Error)) << Error;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.NoOpt = NoOpt;
      Options.OnlyFunctionEntries = {CalleeEntry};
      Options.SourceTypeHints = {{CalleeEntry, Hint}};
      llvm::LLVMContext Context;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Dump;
      llvm::raw_string_ostream OS(Dump);
      Pipeline::dumpMedIR(Result.MedFuncs, OS);
      Pipeline::dumpHighIR(Result.HighFuncs, OS);
      SCOPED_TRACE(Dump);
      ASSERT_EQ(Result.HighFuncs.size(), 1u);
      const auto &Body = Result.HighFuncs.front().Body;
      ASSERT_FALSE(Body.empty());
      ASSERT_EQ(Body.back().Kind, StmtKind::Return);
      ASSERT_TRUE(Body.back().RetVal);
      ASSERT_TRUE(Body.back().RetVal->Type);
      EXPECT_EQ(Body.back().RetVal->Type->Size, 8u);
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        std::string Source;
        llvm::raw_string_ostream SourceOS(Source);
        if (LLVM) {
          auto Module =
              MedLLVMEmitter().emit(Result.MedFuncs, Context, "narrow_read",
                                    Image.Arch, {}, &Image, Image.Format);
          ASSERT_TRUE(Module);
          ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
          ASSERT_TRUE(LLVMCEmitter().emit(*Module, SourceOS, COptions));
        } else {
          ASSERT_TRUE(
              HighCEmitter().emit(Result.HighFuncs, SourceOS, COptions));
        }
        SourceOS.flush();
        Source += R"(
#if defined(__x86_64__) && !defined(_WIN32)
__attribute__((naked, noinline))
static uint64_t original(uint64_t value, uint16_t *low) {
  __asm__ volatile(".byte 0x48,0x89,0xf8,0x66,0x89,0x06,0xc3");
}
#endif
int main(void) {
  uint64_t value = UINT64_C(0x800012345678ffff);
  for (unsigned i = 0; i != 65536; ++i) {
    uint64_t expected = UINT64_C(0xabcdef0123456789), actual = expected;
    uint64_t result = value;
#if defined(__x86_64__) && !defined(_WIN32)
    result = original(value, (uint16_t *)&expected);
#else
    expected = (expected & ~UINT64_C(0xffff)) | (value & 0xffff);
#endif
    uint64_t got = (uintptr_t)narrow_read_return()";
        Source += Pointer ? "(void *)(uintptr_t)value" : "value";
        Source += R"(, (uint16_t *)&actual);
    if (got != result || actual != expected) return 1;
    value ^= value << 13; value ^= value >> 7; value ^= value << 17;
  }
  return 0;
}
)";
        for (const char *Optimization : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Source, {Optimization, "-Werror=int-conversion"});
      }
    }
}

namespace {

struct ReturnWidthShape {
  const char *Name;
  std::vector<uint8_t> Code;
  /// What `Name(a, b)` returns, or null where that is an address of the
  /// image, which the compiled HighC places elsewhere.
  const char *Reference;
};

/// Lift each of \p Shapes, the code of an x86-64 function of two arguments,
/// with and without optimization.  Its result is to have \p Bytes, and its
/// HighC is to return what the reference does, both read as \p Read.
void expectReturnWidth(llvm::ArrayRef<ReturnWidthShape> Shapes, unsigned Bytes,
                       const char *Read) {
  for (const ReturnWidthShape &S : Shapes)
    for (bool NoOpt : {false, true}) {
      SCOPED_TRACE(testing::Message() << S.Name << " " << NoOpt);
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Format = BinaryFormat::ELF;
      Image.Bits = Bitness::Bits64;
      Image.Base = Image.Entry = CalleeEntry;
      Segment Code;
      Code.VA = CalleeEntry;
      Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Code.Data = S.Code;
      Code.Size = Code.FileSz = Code.Data.size();
      auto FunctionSymbol = Symbol::makeFunc(CalleeEntry, Code.Size);
      FunctionSymbol.Name = S.Name;
      Image.Symbols.push_back(std::move(FunctionSymbol));
      Image.Segments.push_back(std::move(Code));
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      Options.NoOpt = NoOpt;
      Options.OnlyFunctionEntries = {CalleeEntry};
      llvm::LLVMContext Context;
      auto Result = Pipeline().run(Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      std::string Dump;
      llvm::raw_string_ostream OS(Dump);
      Pipeline::dumpMedIR(Result.MedFuncs, OS);
      Pipeline::dumpHighIR(Result.HighFuncs, OS);
      SCOPED_TRACE(Dump);
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      ASSERT_TRUE(Result.MedFuncs.front().ReturnType);
      EXPECT_EQ(Result.MedFuncs.front().ReturnType->Size, Bytes);
      ASSERT_EQ(Result.HighFuncs.size(), 1u);
      ASSERT_TRUE(Result.HighFuncs.front().ReturnType);
      EXPECT_EQ(Result.HighFuncs.front().ReturnType->Size, Bytes);
      if (!S.Reference)
        continue;
      CEmitterOptions COptions;
      COptions.TheArch = Image.Arch;
      COptions.Format = Image.Format;
      COptions.Image = &Image;
      std::string Source;
      llvm::raw_string_ostream SourceOS(Source);
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, SourceOS, COptions));
      SourceOS.flush();
      Source += std::string(R"(
int main(void) {
  uint64_t b = UINT64_C(0x800012345678ffff);
  for (unsigned i = 0; i != 4096; ++i) {
    const uint64_t a = i & 1 ? b >> 7 : 0;
    if (()") + Read +
                ")" + S.Name + "(a, b) != (" + Read + ")(" + S.Reference +
                R"()) return 1;
    b ^= b << 13; b ^= b >> 7; b ^= b << 17;
  }
  return 0;
}
)";
      for (const char *Optimization : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source, {Optimization, "-Werror=int-conversion"});
    }
}

} // namespace

TEST(ReturnContract, TheWidestReturnPathTypesAnInferredResult) {
  // One path returns a zero-extended 32-bit value and another all of RAX.
  // Whichever block comes first, the function returns the register: typing
  // it by the 32-bit path truncates the other, in the function and again in
  // every caller that extends the declared result.
  expectReturnWidth(
      {
          // test rdi,rdi; je +3; mov eax,esi; ret; mov rax,rsi; ret
          {"narrow_then_wide",
           {0x48, 0x85, 0xff, 0x74, 0x03, 0x89, 0xf0, 0xc3, 0x48, 0x89, 0xf0,
            0xc3},
           "a ? (uint64_t)(uint32_t)b : b"},
          // test rdi,rdi; je +4; mov rax,rsi; ret; mov eax,esi; ret
          {"wide_then_narrow",
           {0x48, 0x85, 0xff, 0x74, 0x04, 0x48, 0x89, 0xf0, 0xc3, 0x89, 0xf0,
            0xc3},
           "a ? b : (uint64_t)(uint32_t)b"},
          // lea rax,[rdi+rsi*2]; test rdi,rdi; je +3; mov eax,esi; ret; nop;
          // ret: the second return takes what the entry block left in RAX.
          {"narrow_then_earlier",
           {0x48, 0x8d, 0x04, 0x77, 0x48, 0x85, 0xff, 0x74, 0x03, 0x89, 0xf0,
            0xc3, 0x90, 0xc3},
           "a ? (uint64_t)(uint32_t)b : a + b * 2"},
      },
      8, "uint64_t");
}

TEST(ReturnContract, ZeroExtendedAndMaskDefinesTheReturnWord) {
  // test rdi,rdi; setne cl; test rsi,rsi; setne al. Either zero extension
  // makes the upper bytes of the AND zero, even when its other operand
  // still carries incoming register bytes.
  expectReturnWidth(
      {
          // movzx eax,al; and eax,ecx; ret
          {"clear_left",
           {0x48, 0x85, 0xff, 0x0f, 0x95, 0xc1, 0x48, 0x85, 0xf6, 0x0f, 0x95,
            0xc0, 0x0f, 0xb6, 0xc0, 0x21, 0xc8, 0xc3},
           "a && b"},
          // movzx ecx,cl; and eax,ecx; ret
          {"clear_right",
           {0x48, 0x85, 0xff, 0x0f, 0x95, 0xc1, 0x48, 0x85, 0xf6, 0x0f, 0x95,
            0xc0, 0x0f, 0xb6, 0xc9, 0x21, 0xc8, 0xc3},
           "a && b"},
          // OR preserves ECX's upper bytes (the fourth argument).
          {"unmasked_or",
           {0x48, 0x85, 0xff, 0x0f, 0x95, 0xc1, 0x48, 0x85, 0xf6, 0x0f, 0x95,
            0xc0, 0x0f, 0xb6, 0xc0, 0x09, 0xc8, 0xc3},
           nullptr},
      },
      4, "uint32_t");
  // A word extension, unlike the byte mask, still leaves a hole.
  expectReturnWidth(
      {
          {"partial_word",
           {0x48, 0x85, 0xff, 0x0f, 0x95, 0xc1, 0x48, 0x85, 0xf6, 0x0f, 0x95,
            0xc0, 0x0f, 0xb7, 0xc9, 0x21, 0xc8, 0xc3},
           nullptr},
      },
      1, "uint8_t");
}

TEST(ReturnContract, AnAddressOneReturnPathLeavesIsAPointer) {
  // The address is a small number in this image, and one a 32-bit move can
  // write.  It is a pointer all the same: relinked, it need not fit 32 bits.
  expectReturnWidth(
      {
          // test rdi,rdi; jne +3; mov eax,esi; ret; lea rax,[rip+1]; ret;
          // then the quadword the address is of
          {"narrow_then_address",
           {0x48, 0x85, 0xff, 0x75, 0x03, 0x89, 0xf0, 0xc3,
            0x48, 0x8d, 0x05, 0x01, 0x00, 0x00, 0x00, 0xc3,
            0,    0,    0,    0,    0,    0,    0,    0},
           nullptr},
      },
      8, "uint64_t");
}

TEST(ReturnContract, ANarrowWriteThatReachesAReturnKeepsTheResultNarrow) {
  // A return without a write of its own takes the register as the blocks
  // before it left it.  That alone widens nothing: the write that reaches it
  // is a zero-extended 32-bit one here, directly, under a byte `sete` merges
  // in, and under a 16-bit rotate.  These results keep the width they had.
  expectReturnWidth(
      {
          // mov eax,esi; test rdi,rdi; je +1; ret; mov eax,edi; ret
          {"earlier_narrow",
           {0x89, 0xf0, 0x48, 0x85, 0xff, 0x74, 0x01, 0xc3, 0x89, 0xf8, 0xc3},
           "a ? b : a"},
          // test rdi,rdi; je +12; mov eax,esi; cmp rdi,rsi; sete al; je +1;
          // nop; ret; mov eax,edi; ret
          {"merged_low_byte",
           {0x48, 0x85, 0xff, 0x74, 0x0c, 0x89, 0xf0, 0x48, 0x39, 0xf7,
            0x0f, 0x94, 0xc0, 0x74, 0x01, 0x90, 0xc3, 0x89, 0xf8, 0xc3},
           "a ? ((uint32_t)b & 0xffffff00u) | (a == b) : a"},
          // test rdi,rdi; je +14; movzx eax,si; rol ax,8; test rsi,rsi;
          // je +1; nop; ret; movzx eax,si; ret
          {"rotated_word",
           {0x48, 0x85, 0xff, 0x74, 0x0e, 0x0f, 0xb7, 0xc6,
            0x66, 0xc1, 0xc0, 0x08, 0x48, 0x85, 0xf6, 0x74,
            0x01, 0x90, 0xc3, 0x0f, 0xb7, 0xc6, 0xc3},
           "a ? (uint16_t)((uint16_t)b << 8 | (uint16_t)b >> 8) : (uint16_t)b"},
      },
      4, "uint32_t");
}

/// The machine code \p Bytes at CalleeEntry, lifted alone.
LowFunc liftedCode(Arch Target, std::vector<uint8_t> Bytes) {
  BinaryImage Image;
  Image.Arch = Target;
  Image.Format = Target == Arch::X86 ? BinaryFormat::COFF : BinaryFormat::ELF;
  Image.Bits = Target == Arch::X86 ? Bitness::Bits32 : Bitness::Bits64;
  Image.Base = Image.Entry = CalleeEntry;
  Segment Code;
  Code.VA = CalleeEntry;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data = std::move(Bytes);
  Code.Size = Code.FileSz = Code.Data.size();
  Image.Segments.push_back(std::move(Code));
  Decoder Decode;
  EXPECT_TRUE(Decode.init(Image));
  return CFGBuilder().build(Image, Decode, CalleeEntry);
}

TEST(ReturnContracts, ClearingCallUsedRegistersIsNotAnIntegerResult) {
  // GCC -fzero-call-used-regs=all, SysV x64. A real return of zero
  // clears EAX before the x87 stack, not among the discarded registers.
  enum class Tail { Void, Zero, Word, Partial };
  for (auto Kind : {Tail::Void, Tail::Zero, Tail::Word, Tail::Partial}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits64;
    Image.Base = Image.Entry = CalleeEntry;
    Segment Code;
    Code.VA = CalleeEntry;
    Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    auto &B = Code.Data;
    B = {0x89, 0x37}; // *rdi = esi
    if (Kind == Tail::Zero)
      B.insert(B.end(), {0x31, 0xc0});
    if (Kind == Tail::Word || Kind == Tail::Partial)
      B.insert(B.end(), {0x89, 0xf0}); // mov eax, esi
    for (int I = 0; I < 8; ++I)
      B.insert(B.end(), {0xd9, 0xee}); // fldz
    for (int I = 0; I < 8; ++I)
      B.insert(B.end(), {0xdd, 0xd8}); // fstp st(0)
    if (Kind == Tail::Void)
      B.insert(B.end(), {0x31, 0xc0});
    B.insert(B.end(), {0x31, 0xd2, 0x31, 0xc9, 0x31, 0xf6, 0x31, 0xff});
    for (unsigned I = 0; I < 8; ++I)
      B.insert(B.end(), {0x66, 0x0f, 0xef, static_cast<uint8_t>(0xc0 + I * 9)});
    for (unsigned I = 0; I < 4; ++I)
      B.insert(B.end(), {0x45, 0x31, static_cast<uint8_t>(0xc0 + I * 9)});
    for (unsigned I = 0; I < 8; ++I)
      B.insert(B.end(),
               {0x66, 0x45, 0x0f, 0xef, static_cast<uint8_t>(0xc0 + I * 9)});
    if (Kind == Tail::Partial)
      B.resize(B.size() - 5); // XMM15 left intact
    B.push_back(0xc3);
    Code.Size = Code.FileSz = B.size();
    auto Function = Symbol::makeFunc(CalleeEntry, B.size());
    Function.Name = "set_value";
    Image.Symbols.push_back(std::move(Function));
    Image.Segments.push_back(std::move(Code));
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries = {CalleeEntry};
    llvm::LLVMContext Context;
    auto Result = Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    EXPECT_EQ(Result.MedFuncs.front().ReturnsNoValue, Kind == Tail::Void);
    CEmitterOptions COptions;
    COptions.TheArch = Image.Arch;
    COptions.Format = Image.Format;
    COptions.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, COptions));
    EXPECT_EQ(Source.find("void set_value(") != std::string::npos,
              Kind == Tail::Void);
    EXPECT_EQ(Source.find("zero_call_used_regs(\"all\")") != std::string::npos,
              Kind != Tail::Partial);
    EXPECT_EQ(Source.find("fldz") != std::string::npos, Kind == Tail::Partial);
    if (Kind != Tail::Void) {
      const auto At = Source.find(" set_value(");
      ASSERT_NE(At, std::string::npos);
      EXPECT_NE(Source.find("return ", At), std::string::npos);
    }
  }
}

TEST(ReturnComputations, AResultMadeForAReturnAloneShowsAValue) {
  struct Case {
    const char *Name;
    Arch Target;
    std::vector<uint8_t> Bytes;
    bool Made;
  };
  for (const Case &C : std::vector<Case>{
           // mov r8d,edi; mov eax,r8d; ret
           {"what the function kept",
            Arch::X64,
            {0x41, 0x89, 0xf8, 0x44, 0x89, 0xc0, 0xc3},
            true},
           // lea eax,[rdi+3]; ret
           {"a sum", Arch::X64, {0x8d, 0x47, 0x03, 0xc3}, true},
           // cmp edi,esi; setl al; movzx eax,al; ret
           {"a test",
            Arch::X64,
            {0x39, 0xf7, 0x0f, 0x9c, 0xc0, 0x0f, 0xb6, 0xc0, 0xc3},
            true},
           // lea eax,[rdi+3]; test esi,esi; je +1; nop; ret
           {"a sum no way on reads",
            Arch::X64,
            {0x8d, 0x47, 0x03, 0x85, 0xf6, 0x74, 0x01, 0x90, 0xc3},
            true},
           // add w0,w1,#3; ret
           {"an arm64 sum",
            Arch::AArch64,
            {0x20, 0x0c, 0x00, 0x11, 0xc0, 0x03, 0x5f, 0xd6},
            true},
           // mov w8,w1; mov w0,w8; ret
           {"what an arm64 function kept",
            Arch::AArch64,
            {0xe8, 0x03, 0x01, 0x2a, 0xe0, 0x03, 0x08, 0x2a, 0xc0, 0x03, 0x5f,
             0xd6},
            true},
           // mov rax,rdi; ret: a register may hold an argument by the way.
           {"an argument", Arch::X64, {0x48, 0x89, 0xf8, 0xc3}, false},
           // mov al,dil; ret
           {"a byte of an argument",
            Arch::X64,
            {0x40, 0x88, 0xf8, 0xc3},
            false},
           // mov eax,5; ret
           {"a constant", Arch::X64, {0xb8, 5, 0, 0, 0, 0xc3}, false},
           // xor eax,eax; ret
           {"zero", Arch::X64, {0x31, 0xc0, 0xc3}, false},
           // mov eax,[rdi]; ret: a volatile read may have no use.
           {"a load", Arch::X64, {0x8b, 0x07, 0xc3}, false},
           // lea ecx,[rdi+3]; ret
           {"another register", Arch::X64, {0x8d, 0x4f, 0x03, 0xc3}, false},
           // lea eax,[rdi+3]; mov [rsi],eax; ret
           {"a sum stored",
            Arch::X64,
            {0x8d, 0x47, 0x03, 0x89, 0x06, 0xc3},
            false},
           // lea eax,[rdi+3]; test esi,esi; je +2; mov [rsi],eax; ret
           {"a sum one way stores",
            Arch::X64,
            {0x8d, 0x47, 0x03, 0x85, 0xf6, 0x74, 0x02, 0x89, 0x06, 0xc3},
            false},
           // sub eax,edi; jne +1; nop; ret
           {"a difference tested",
            Arch::X64,
            {0x29, 0xf8, 0x75, 0x01, 0x90, 0xc3},
            false},
           // lea eax,[rdi+3]; mov eax,1; ret
           {"a sum replaced",
            Arch::X64,
            {0x8d, 0x47, 0x03, 0xb8, 1, 0, 0, 0, 0xc3},
            false},
           // lea eax,[rdi+3]; jmp rsi
           {"a sum handed on",
            Arch::X64,
            {0x8d, 0x47, 0x03, 0xff, 0xe6},
            false},
           // mov x0,x1; ret
           {"an arm64 argument",
            Arch::AArch64,
            {0xe0, 0x03, 0x01, 0xaa, 0xc0, 0x03, 0x5f, 0xd6},
            false},
           // add w0,w1,#3; str w0,[x2]; ret
           {"an arm64 sum stored",
            Arch::AArch64,
            {0x20, 0x0c, 0x00, 0x11, 0x40, 0x00, 0x00, 0xb9, 0xc0, 0x03, 0x5f,
             0xd6},
            false},
       }) {
    SCOPED_TRACE(C.Name);
    const LowFunc Low = liftedCode(C.Target, C.Bytes);
    EXPECT_EQ(computesResultForReturn(Low, getTargetRegInfo(C.Target)), C.Made);
  }
}

TEST(ReturnComputations, AFilterComputesItsOwnResult) {
  // lea eax,[ecx+3]; ret
  auto Low = liftedCode(Arch::X86, {0x8d, 0x41, 0x03, 0xc3});
  const auto &TRI = getTargetRegInfo(Arch::X86);
  ASSERT_TRUE(computesResultForReturn(Low, TRI));
  auto &Chain = Low.ExceptionMetadata.emplace().Registration.emplace();
  Chain.Scopes.emplace_back().FilterVA = CalleeEntry;
  auto &Display = Low.RegistrationStates.emplace().Display.emplace();
  auto &Code = Display.Stretches.emplace_back();
  Code.Range = {CalleeEntry, CalleeEntry + 4};
  Code.Owner = CalleeEntry;
  EXPECT_FALSE(computesResultForReturn(Low, TRI));
  // An ordinary path sharing the epilogue still computes a result.
  Code.Owner = 0;
  EXPECT_TRUE(computesResultForReturn(Low, TRI));
  Display.FinallyReturns.insert(CalleeEntry + 3);
  EXPECT_FALSE(computesResultForReturn(Low, TRI));
  Display.FinallyReturns.clear();
  EXPECT_TRUE(computesResultForReturn(Low, TRI));
}

TEST(ReturnContracts, AResultMadeForAReturnOutweighsWhatACallLeft) {
  // One path hands back what a routine that returns nothing left, the other a
  // sum. A compiler that made the sum for the return meant a value; where the
  // sum has another use, the call's path shows the function returns none. A
  // path that never wrote the register shows it whatever the code computes.
  constexpr va_t Nothing = 0x3000;
  for (bool Made : {false, true})
    for (bool Unwritten : {false, true}) {
      SCOPED_TRACE(Made);
      SCOPED_TRACE(Unwritten);
      MedFunc F =
          branching(CalleeEntry, operation(NdOp::INT_ADD, rax(1),
                                           {temporary(5), temporary(6)}));
      if (!Unwritten)
        F.Blocks[1].Ops = {callTo(Nothing, 2), returning(rax(2))};
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Format = BinaryFormat::ELF;
      PipelineResult Result;
      Result.MedFuncs = {
          F, function(Nothing, {block({seed(), returning(rax(0))})})};
      Result.LowFuncs = {liftedCode(
          Arch::X64,
          Made ? std::vector<uint8_t>{0x8d, 0x47, 0x03, 0xc3}
               : std::vector<uint8_t>{0x8d, 0x47, 0x03, 0x89, 0x06, 0xc3})};
      settleReturnContracts(Image, Result, nullptr);
      EXPECT_EQ(Result.MedFuncs.front().ReturnsNoValue, !Made || Unwritten);
    }
}

TEST(ReturnContracts, AGuardOnlySelectsInItsOwnUnmodifiedArm) {
  for (bool Redefined : {false, true}) {
    HighFunc F;
    auto V = inRegister(armreg::R2, 4, 2, 1);
    V.TheArch = Arch::ARM;
    auto Guard = HighExpr::makeVar(V, NdType::makeInt(4));
    auto Selected =
        HighExpr::makeBinop(NdOp::SELECT, Guard, HighExpr::makeConst(23, 4));
    Selected->Operands.push_back(HighExpr::makeUndef(4));
    Selected->Type = Selected->Operands[1]->Type;
    HighStmt Branch;
    Branch.Kind = StmtKind::If;
    Branch.Cond = Guard;
    if (Redefined) {
      auto &Reassign = Branch.Body.emplace_back();
      Reassign.Kind = StmtKind::Assign;
      Reassign.Dst = Guard;
      Reassign.Val = HighExpr::makeConst(0, 4);
    }
    auto &Return = Branch.Body.emplace_back();
    Return.Kind = StmtKind::Return;
    Return.RetVal = Selected;
    F.Body.push_back(std::move(Branch));
    auto &Other = F.Body.emplace_back();
    Other.Kind = StmtKind::Return;
    Other.RetVal = Selected;
    nameRepeatedValues(F);
    EXPECT_EQ(F.Body.front().Body.back().RetVal->Kind,
              Redefined ? ExprKind::BinOp : ExprKind::Const);
    EXPECT_EQ(F.Body.back().RetVal->Kind, ExprKind::BinOp);
    EXPECT_EQ(Selected->Operands.back()->Kind, ExprKind::Undef);
  }
}
